#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <d3d11.h>
#include <dxgi1_4.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <mftransform.h>
#include <icodecapi.h>
#include <codecapi.h>
#include <wrl/client.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

struct DecodedFrameInfo {
    ComPtr<ID3D11Texture2D> nv12Texture; // Private GPU texture (if gpuZeroCopy == true)
    UINT subresource = 0;
    std::vector<uint8_t> cpuNv12;        // Fallback CPU buffer (if gpuZeroCopy == false)
    int cpuStride = 0;
    int codedWidth = 0;
    int codedHeight = 0;
    int cropX = 0;
    int cropY = 0;
    int displayWidth = 0;
    int displayHeight = 0;
    bool fullRange = false;
    bool bt601 = false;
    bool gpuZeroCopy = false;
    uint64_t ptsUs = 0;
    double decodeMs = 0.0;
};

class MfVideoDecoder {
public:
    MfVideoDecoder() = default;
    ~MfVideoDecoder() { shutdown(); }

    bool init(ID3D11Device* d3dDevice, ID3D11DeviceContext* d3dCtx,
              const std::string& codec, int width, int height, std::string& outInfo, std::string& outErr) {
        shutdown();

        device_ = d3dDevice;
        ctx_ = d3dCtx;
        codec_ = codec;
        width_ = width > 0 ? width : 1920;
        height_ = height > 0 ? height : 1080;
        displayWidth_ = width_;
        displayHeight_ = height_;
        cropX_ = 0;
        cropY_ = 0;
        fullRange_ = false;
        bt601_ = false;
        isAsync_ = false;
        isHardware_ = false;
        pendingNeedInput_ = 0;
        inputCount_ = 0;
        outputCount_ = 0;
        inFlightPts_.clear();

        if (!device_ || !ctx_) {
            outErr = "D3D11 device is null";
            return false;
        }

        // Create DXGI device manager bound to our D3D11 device for zero-copy hardware decoding
        UINT resetToken = 0;
        HRESULT hr = MFCreateDXGIDeviceManager(&resetToken, &dxgiMgr_);
        if (FAILED(hr)) {
            outErr = "MFCreateDXGIDeviceManager failed";
            return false;
        }
        hr = dxgiMgr_->ResetDevice(device_.Get(), resetToken);
        if (FAILED(hr)) {
            outErr = "IMFDXGIDeviceManager::ResetDevice failed";
            return false;
        }

        GUID subtype = (codec_ == "h264" || codec_ == "avc") ? MFVideoFormat_H264 : MFVideoFormat_HEVC;

        // Enumerate decoder MFTs: prefer hardware first, then fallback to software
        MFT_REGISTER_TYPE_INFO outType{MFMediaType_Video, MFVideoFormat_NV12};

        std::vector<GUID> subtypesToTry;
        if (subtype == MFVideoFormat_HEVC) {
            subtypesToTry.push_back(MFVideoFormat_HEVC);
            subtypesToTry.push_back(MFVideoFormat_HEVC_ES);
        } else {
            subtypesToTry.push_back(MFVideoFormat_H264);
        }

        const UINT32 flagsList[] = {
            MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
            MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER,
            MFT_ENUM_FLAG_SYNCMFT  | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER,
            MFT_ENUM_FLAG_ALL
        };

        std::string chosenName;
        for (const GUID& trySub : subtypesToTry) {
            if (mft_) break;
            MFT_REGISTER_TYPE_INFO inType{MFMediaType_Video, trySub};
            for (int pass = 0; pass < 4 && !mft_; ++pass) {
                IMFActivate** activates = nullptr;
                UINT32 count = 0;
                const MFT_REGISTER_TYPE_INFO* pOut = (pass < 2) ? &outType : nullptr;
                hr = MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER, flagsList[pass], &inType, pOut, &activates, &count);
                if (FAILED(hr) || count == 0) {
                    if (activates) CoTaskMemFree(activates);
                    continue;
                }

                for (UINT32 i = 0; i < count; ++i) {
                    UINT32 mftFlags = 0;
                    activates[i]->GetUINT32(MF_TRANSFORM_FLAGS_Attribute, &mftFlags);
                    WCHAR* friendly = nullptr;
                    UINT32 friendlyLen = 0;
                    std::string name = "VideoDecoderMFT";
                    if (SUCCEEDED(activates[i]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &friendly, &friendlyLen)) && friendly) {
                        int n = WideCharToMultiByte(CP_UTF8, 0, friendly, -1, nullptr, 0, nullptr, nullptr);
                        if (n > 1) {
                            name.resize(n - 1);
                            WideCharToMultiByte(CP_UTF8, 0, friendly, -1, &name[0], n, nullptr, nullptr);
                        }
                        CoTaskMemFree(friendly);
                    }

                    ComPtr<IMFTransform> candidate;
                    if (SUCCEEDED(activates[i]->ActivateObject(IID_PPV_ARGS(&candidate))) && candidate) {
                        if (configureMft(candidate.Get(), trySub, (pass < 2))) {
                            mft_ = candidate;
                            isHardware_ = (pass < 2) || ((mftFlags & MFT_ENUM_FLAG_HARDWARE) != 0);
                            chosenName = name;
                            break;
                        } else {
                            candidate->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
                            activates[i]->ShutdownObject();
                        }
                    }
                }

                for (UINT32 i = 0; i < count; ++i) activates[i]->Release();
                CoTaskMemFree(activates);
            }
        }

        if (!mft_) {
            outErr = "No suitable Media Foundation decoder found for codec '" + codec_ + "'";
            if (subtype == MFVideoFormat_HEVC) {
                outErr += " (verify Microsoft HEVC Video Extension is installed)";
            }
            return false;
        }

        // Start streaming
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);

        // Prime initial event state for async MFTs
        if (isAsync_) {
            drainAsyncEvents(nullptr);
        }

        outInfo = chosenName + (isHardware_ ? " [HW" : " [SW") + (isAsync_ ? "/Async]" : "/Sync]") +
                  (d3dBound_ ? " +D3D11" : " +SysMem") +
                  ((lowLatencyOk_ || mfLowLatOk_) ? " +LowLat" : "") +
                  (d3dAware_ ? " (ZeroCopy)" : "");
        return true;
    }

    void shutdown() {
        if (mft_) {
            mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
            mft_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
            mft_.Reset();
        }
        eventGen_.Reset();
        dxgiMgr_.Reset();
        privateNv12_[0].Reset();
        privateNv12_[1].Reset();
        privateIdx_ = 0;
        privateW_ = 0;
        privateH_ = 0;
        device_.Reset();
        ctx_.Reset();
        inFlightPts_.clear();
        pendingNeedInput_ = 0;
    }

    bool isHardware() const { return isHardware_; }
    const std::string& codec() const { return codec_; }

    // Feeds one Annex-B access unit and retrieves 0 or more decoded frames (latest returned in outFrame if any).
    // Returns true if processing succeeded (even if decoder needs more input), false on fatal error.
    bool decodeAccessUnit(const uint8_t* data, size_t size, uint64_t ptsUs, bool isKeyframe,
                          bool& hasFrame, DecodedFrameInfo& outFrame, std::string& outErr) {
        hasFrame = false;
        if (!mft_ || !data || size == 0) return false;

        // Build IMFSample containing Annex-B bytes
        ComPtr<IMFMediaBuffer> buf;
        HRESULT hr = MFCreateMemoryBuffer(static_cast<DWORD>(size), &buf);
        if (FAILED(hr)) {
            outErr = "MFCreateMemoryBuffer failed";
            return false;
        }
        BYTE* dst = nullptr;
        if (FAILED(buf->Lock(&dst, nullptr, nullptr))) {
            outErr = "IMFMediaBuffer::Lock failed";
            return false;
        }
        memcpy(dst, data, size);
        buf->Unlock();
        buf->SetCurrentLength(static_cast<DWORD>(size));

        ComPtr<IMFSample> sample;
        hr = MFCreateSample(&sample);
        if (FAILED(hr)) {
            outErr = "MFCreateSample failed";
            return false;
        }
        sample->AddBuffer(buf.Get());
        sample->SetSampleTime(static_cast<LONGLONG>(ptsUs * 10)); // 100-ns units
        if (isKeyframe) {
            sample->SetUINT32(MFSampleExtension_CleanPoint, TRUE);
        }

        uint64_t submitUs = nowUs();

        if (isAsync_) {
            // Wait briefly for METransformNeedInput (also draining any ready output frames!)
            int safety = 0;
            while (pendingNeedInput_ == 0 && safety < 200) {
                DecodedFrameInfo tmp;
                bool got = false;
                if (!drainAsyncEvents(&tmp, &got, 5)) {
                    break;
                }
                if (got) {
                    outFrame = std::move(tmp);
                    hasFrame = true;
                }
                ++safety;
            }
            if (pendingNeedInput_ == 0) {
                // Decoder queue saturated; drop safely rather than deadlock
                outErr = "Async MFT input queue stalled";
                return false;
            }
            hr = mft_->ProcessInput(0, sample.Get(), 0);
            if (SUCCEEDED(hr)) {
                --pendingNeedInput_;
                ++inputCount_;
                inFlightPts_.push_back({ptsUs, submitUs});
                if (inFlightPts_.size() > 64) inFlightPts_.erase(inFlightPts_.begin());
            } else {
                outErr = "Async ProcessInput failed: hr=" + hexHr(hr);
                return false;
            }

            // Immediately drain all available outputs (non-blocking) for minimum latency
            int loops = 0;
            while (loops < 32) {
                DecodedFrameInfo tmp;
                bool got = false;
                if (!drainAsyncEvents(&tmp, &got, 0)) break;
                if (got) {
                    outFrame = std::move(tmp);
                    hasFrame = true;
                } else {
                    break;
                }
                ++loops;
            }
            // Also poll briefly if we haven't gotten a frame yet and decoder is low-latency
            if (!hasFrame && isKeyframe) {
                for (int w = 0; w < 5; ++w) {
                    DecodedFrameInfo tmp;
                    bool got = false;
                    if (!drainAsyncEvents(&tmp, &got, 2)) break;
                    if (got) {
                        outFrame = std::move(tmp);
                        hasFrame = true;
                        break;
                    }
                }
            }
            return true;
        }

        // Synchronous MFT path
        hr = mft_->ProcessInput(0, sample.Get(), 0);
        if (hr == MF_E_NOTACCEPTING) {
            // Drain pending output first, then retry input
            drainSyncOutputs(hasFrame, outFrame);
            hr = mft_->ProcessInput(0, sample.Get(), 0);
        }
        if (FAILED(hr)) {
            outErr = "Sync ProcessInput failed: hr=" + hexHr(hr);
            return false;
        }
        ++inputCount_;
        inFlightPts_.push_back({ptsUs, submitUs});
        if (inFlightPts_.size() > 64) inFlightPts_.erase(inFlightPts_.begin());

        drainSyncOutputs(hasFrame, outFrame);
        return true;
    }

private:
    struct PtsEntry {
        uint64_t ptsUs;
        uint64_t submitUs;
    };

    static uint64_t nowUs() {
        static LARGE_INTEGER freq = [] {
            LARGE_INTEGER f{};
            QueryPerformanceFrequency(&f);
            return f;
        }();
        LARGE_INTEGER cnt{};
        QueryPerformanceCounter(&cnt);
        return static_cast<uint64_t>((static_cast<long double>(cnt.QuadPart) * 1000000.0L) /
                                     static_cast<long double>(freq.QuadPart));
    }

    static std::string hexHr(HRESULT hr) {
        char buf[32];
        snprintf(buf, sizeof(buf), "0x%08lX", static_cast<unsigned long>(hr));
        return buf;
    }

    bool configureMft(IMFTransform* mft, const GUID& inputSubtype, bool expectD3D) {
        ComPtr<IMFAttributes> attrs;
        if (SUCCEEDED(mft->GetAttributes(&attrs)) && attrs) {
            UINT32 asyncVal = 0;
            if (SUCCEEDED(attrs->GetUINT32(MF_TRANSFORM_ASYNC, &asyncVal)) && asyncVal != 0) {
                if (FAILED(attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE))) {
                    return false;
                }
                isAsync_ = true;
            } else {
                isAsync_ = false;
            }
            // Enable low-latency decoding at the MFT attribute level
            mfLowLatOk_ = SUCCEEDED(attrs->SetUINT32(MF_LOW_LATENCY, TRUE));
            UINT32 d3dAware = 0;
            d3dAware_ = SUCCEEDED(attrs->GetUINT32(MF_SA_D3D11_AWARE, &d3dAware)) && (d3dAware != 0);
        }

        // Enable AVLowLatencyMode via ICodecAPI (critical for zero B-frame / zero reorder delay!)
        lowLatencyOk_ = false;
        lowLatHr_ = E_NOINTERFACE;
        ComPtr<ICodecAPI> codecApi;
        if (SUCCEEDED(mft->QueryInterface(IID_PPV_ARGS(&codecApi))) && codecApi) {
            VARIANT vt{};
            vt.vt = VT_BOOL;
            vt.boolVal = VARIANT_TRUE;
            lowLatHr_ = codecApi->SetValue(&CODECAPI_AVLowLatencyMode, &vt);
            if (FAILED(lowLatHr_)) {
                // Some MFTs accept VT_UI4 instead of VT_BOOL
                VARIANT vtU{};
                vtU.vt = VT_UI4;
                vtU.ulVal = 1;
                HRESULT hr2 = codecApi->SetValue(&CODECAPI_AVLowLatencyMode, &vtU);
                if (SUCCEEDED(hr2)) lowLatHr_ = hr2;
            }
            lowLatencyOk_ = SUCCEEDED(lowLatHr_);
            if (inputSubtype == MFVideoFormat_H264) {
                VARIANT vtH{};
                vtH.vt = VT_BOOL;
                vtH.boolVal = VARIANT_TRUE;
                codecApi->SetValue(&CODECAPI_AVDecVideoAcceleration_H264, &vtH);
            }
        }

        // Bind our D3D11 DXGI device manager
        d3dBound_ = false;
        if (dxgiMgr_) {
            HRESULT d3dHr = mft->ProcessMessage(
                MFT_MESSAGE_SET_D3D_MANAGER,
                reinterpret_cast<ULONG_PTR>(dxgiMgr_.Get()));
            d3dBound_ = SUCCEEDED(d3dHr);
            if (!d3dBound_ && expectD3D && d3dAware_) {
                return false;
            }
        }

        // Input media type
        ComPtr<IMFMediaType> inType;
        if (FAILED(MFCreateMediaType(&inType))) return false;
        inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        inType->SetGUID(MF_MT_SUBTYPE, inputSubtype);
        MFSetAttributeSize(inType.Get(), MF_MT_FRAME_SIZE, static_cast<UINT32>(width_), static_cast<UINT32>(height_));
        MFSetAttributeRatio(inType.Get(), MF_MT_FRAME_RATE, 120, 1);
        inType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        if (FAILED(mft->SetInputType(0, inType.Get(), 0))) {
            // Try without frame size/rate hints
            ComPtr<IMFMediaType> minIn;
            MFCreateMediaType(&minIn);
            minIn->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            minIn->SetGUID(MF_MT_SUBTYPE, inputSubtype);
            if (FAILED(mft->SetInputType(0, minIn.Get(), 0))) {
                return false;
            }
        }

        if (!selectNv12OutputType(mft)) {
            return false;
        }

        // For async MFTs, grab IMFMediaEventGenerator
        if (isAsync_) {
            if (FAILED(mft->QueryInterface(IID_PPV_ARGS(&eventGen_)))) {
                return false;
            }
        }

        return true;
    }

    bool selectNv12OutputType(IMFTransform* mft) {
        ComPtr<IMFMediaType> chosen;
        for (DWORD idx = 0;; ++idx) {
            ComPtr<IMFMediaType> candidate;
            HRESULT hr = mft->GetOutputAvailableType(0, idx, &candidate);
            if (hr == MF_E_NO_MORE_TYPES || FAILED(hr)) break;
            GUID sub = GUID_NULL;
            if (SUCCEEDED(candidate->GetGUID(MF_MT_SUBTYPE, &sub)) && sub == MFVideoFormat_NV12) {
                chosen = candidate;
                break;
            }
        }
        if (!chosen) return false;
        if (FAILED(mft->SetOutputType(0, chosen.Get(), 0))) return false;
        readOutputFormat(chosen.Get());
        return true;
    }

    void readOutputFormat(IMFMediaType* type) {
        UINT32 w = 0, h = 0;
        if (SUCCEEDED(MFGetAttributeSize(type, MF_MT_FRAME_SIZE, &w, &h)) && w > 0 && h > 0) {
            width_ = static_cast<int>(w);
            height_ = static_cast<int>(h);
            displayWidth_ = width_;
            displayHeight_ = height_;
            cropX_ = 0;
            cropY_ = 0;
        }

        MFVideoArea area{};
        UINT32 blobSize = 0;
        if (SUCCEEDED(type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&area), sizeof(area), &blobSize)) &&
            blobSize == sizeof(area) && area.Area.cx > 0 && area.Area.cy > 0) {
            cropX_ = static_cast<int>(area.OffsetX.value);
            cropY_ = static_cast<int>(area.OffsetY.value);
            displayWidth_ = static_cast<int>(area.Area.cx);
            displayHeight_ = static_cast<int>(area.Area.cy);
        }

        UINT32 nomRange = 0;
        if (SUCCEEDED(type->GetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, &nomRange))) {
            fullRange_ = (nomRange == MFNominalRange_0_255);
        }

        UINT32 primaries = 0;
        if (SUCCEEDED(type->GetUINT32(MF_MT_VIDEO_PRIMARIES, &primaries))) {
            bt601_ = (primaries == MFVideoPrimaries_SMPTE170M || primaries == MFVideoPrimaries_BT470_2_SysBG);
        }
    }

    bool ensurePrivateNv12(UINT w, UINT h, DXGI_FORMAT fmt) {
        if (privateNv12_[0] && privateNv12_[1] && privateW_ == w && privateH_ == h && privateFmt_ == fmt) {
            return true;
        }
        privateNv12_[0].Reset();
        privateNv12_[1].Reset();
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = w;
        desc.Height = h;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = fmt;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        desc.CPUAccessFlags = 0;
        if (FAILED(device_->CreateTexture2D(&desc, nullptr, &privateNv12_[0])) ||
            FAILED(device_->CreateTexture2D(&desc, nullptr, &privateNv12_[1]))) {
            privateNv12_[0].Reset();
            privateNv12_[1].Reset();
            return false;
        }
        privateIdx_ = 0;
        privateW_ = w;
        privateH_ = h;
        privateFmt_ = fmt;
        return true;
    }

    double popDecodeLatencyMs(uint64_t outPtsUs) {
        uint64_t now = nowUs();
        if (!inFlightPts_.empty()) {
            // Find matching PTS if present, otherwise oldest
            size_t matchIdx = 0;
            for (size_t i = 0; i < inFlightPts_.size(); ++i) {
                if (inFlightPts_[i].ptsUs == outPtsUs) {
                    matchIdx = i;
                    break;
                }
            }
            uint64_t submitUs = inFlightPts_[matchIdx].submitUs;
            inFlightPts_.erase(inFlightPts_.begin() + static_cast<ptrdiff_t>(matchIdx));
            if (now >= submitUs) {
                return static_cast<double>(now - submitUs) / 1000.0;
            }
        }
        return 0.0;
    }

    bool pullOneOutput(DecodedFrameInfo& outFrame, bool& streamChanged) {
        streamChanged = false;
        MFT_OUTPUT_STREAM_INFO info{};
        if (FAILED(mft_->GetOutputStreamInfo(0, &info))) return false;

        bool mftProvides = (info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;

        ComPtr<IMFSample> callerSample;
        MFT_OUTPUT_DATA_BUFFER outBuf{};
        outBuf.dwStreamID = 0;

        if (!mftProvides) {
            ComPtr<IMFMediaBuffer> buf;
            DWORD cb = info.cbSize > 0 ? info.cbSize : static_cast<DWORD>(width_ * height_ * 3 / 2);
            if (FAILED(MFCreateMemoryBuffer(cb, &buf))) return false;
            if (FAILED(MFCreateSample(&callerSample))) return false;
            callerSample->AddBuffer(buf.Get());
            outBuf.pSample = callerSample.Get();
        }

        DWORD status = 0;
        HRESULT hr = mft_->ProcessOutput(0, 1, &outBuf, &status);

        if (outBuf.pEvents) {
            outBuf.pEvents->Release();
            outBuf.pEvents = nullptr;
        }

        if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
            if (outBuf.pSample && mftProvides) outBuf.pSample->Release();
            selectNv12OutputType(mft_.Get());
            streamChanged = true;
            return false;
        }
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT || FAILED(hr)) {
            if (outBuf.pSample && mftProvides) outBuf.pSample->Release();
            return false;
        }

        ComPtr<IMFSample> resultSample;
        if (mftProvides) {
            resultSample.Attach(outBuf.pSample);
        } else {
            resultSample = callerSample;
        }
        if (!resultSample) return false;

        LONGLONG sampleTime = 0;
        uint64_t ptsUs = 0;
        if (SUCCEEDED(resultSample->GetSampleTime(&sampleTime)) && sampleTime >= 0) {
            ptsUs = static_cast<uint64_t>(sampleTime / 10);
        }

        ComPtr<IMFMediaBuffer> mediaBuf;
        if (FAILED(resultSample->GetBufferByIndex(0, &mediaBuf)) || !mediaBuf) {
            return false;
        }

        ++outputCount_;
        double decodeMs = popDecodeLatencyMs(ptsUs);

        // Zero-copy GPU path: QI for IMFDXGIBuffer -> ID3D11Texture2D
        ComPtr<IMFDXGIBuffer> dxgiBuf;
        if (SUCCEEDED(mediaBuf.As(&dxgiBuf)) && dxgiBuf) {
            ComPtr<ID3D11Texture2D> srcTex;
            UINT subIdx = 0;
            if (SUCCEEDED(dxgiBuf->GetResource(IID_PPV_ARGS(&srcTex))) &&
                SUCCEEDED(dxgiBuf->GetSubresourceIndex(&subIdx)) && srcTex) {
                D3D11_TEXTURE2D_DESC sd{};
                srcTex->GetDesc(&sd);
                if (sd.Format == DXGI_FORMAT_NV12 && ensurePrivateNv12(sd.Width, sd.Height, sd.Format)) {
                    // Ping-pong GPU-side copy releases decoder surface immediately without forcing Flush()
                    ComPtr<ID3D11Texture2D> dstTex = privateNv12_[privateIdx_];
                    privateIdx_ ^= 1;
                    ctx_->CopySubresourceRegion(dstTex.Get(), 0, 0, 0, 0, srcTex.Get(), subIdx, nullptr);

                    outFrame.nv12Texture = dstTex;
                    outFrame.subresource = 0;
                    outFrame.codedWidth = static_cast<int>(sd.Width);
                    outFrame.codedHeight = static_cast<int>(sd.Height);
                    outFrame.cropX = cropX_;
                    outFrame.cropY = cropY_;
                    outFrame.displayWidth = displayWidth_ > 0 ? displayWidth_ : static_cast<int>(sd.Width);
                    outFrame.displayHeight = displayHeight_ > 0 ? displayHeight_ : static_cast<int>(sd.Height);
                    outFrame.fullRange = fullRange_;
                    outFrame.bt601 = bt601_;
                    outFrame.gpuZeroCopy = true;
                    outFrame.ptsUs = ptsUs;
                    outFrame.decodeMs = decodeMs;
                    return true;
                }
            }
        }

        // Software/system-memory NV12 fallback path
        ComPtr<IMF2DBuffer> buf2d;
        if (SUCCEEDED(mediaBuf.As(&buf2d)) && buf2d) {
            BYTE* scan0 = nullptr;
            LONG pitch = 0;
            if (SUCCEEDED(buf2d->Lock2D(&scan0, &pitch)) && scan0 && pitch > 0) {
                size_t totalRows = static_cast<size_t>(height_) * 3 / 2;
                outFrame.cpuNv12.resize(static_cast<size_t>(pitch) * totalRows);
                memcpy(outFrame.cpuNv12.data(), scan0, outFrame.cpuNv12.size());
                buf2d->Unlock2D();
                outFrame.cpuStride = static_cast<int>(pitch);
            } else {
                return false;
            }
        } else {
            BYTE* ptr = nullptr;
            DWORD curLen = 0;
            if (SUCCEEDED(mediaBuf->Lock(&ptr, nullptr, &curLen)) && ptr && curLen > 0) {
                outFrame.cpuNv12.assign(ptr, ptr + curLen);
                mediaBuf->Unlock();
                outFrame.cpuStride = width_;
            } else {
                return false;
            }
        }

        outFrame.codedWidth = width_;
        outFrame.codedHeight = height_;
        outFrame.cropX = cropX_;
        outFrame.cropY = cropY_;
        outFrame.displayWidth = displayWidth_ > 0 ? displayWidth_ : width_;
        outFrame.displayHeight = displayHeight_ > 0 ? displayHeight_ : height_;
        outFrame.fullRange = fullRange_;
        outFrame.bt601 = bt601_;
        outFrame.gpuZeroCopy = false;
        outFrame.ptsUs = ptsUs;
        outFrame.decodeMs = decodeMs;
        return true;
    }

    void drainSyncOutputs(bool& hasFrame, DecodedFrameInfo& outFrame) {
        for (int i = 0; i < 16; ++i) {
            DecodedFrameInfo tmp;
            bool changed = false;
            if (pullOneOutput(tmp, changed)) {
                outFrame = std::move(tmp);
                hasFrame = true;
            } else if (changed) {
                continue;
            } else {
                break;
            }
        }
    }

    bool drainAsyncEvents(DecodedFrameInfo* outFrame, bool* gotFrame = nullptr, DWORD waitMs = 0) {
        if (gotFrame) *gotFrame = false;
        if (!eventGen_) return false;

        uint64_t deadlineUs = nowUs() + static_cast<uint64_t>(waitMs) * 1000ULL;
        ComPtr<IMFMediaEvent> ev;
        for (;;) {
            HRESULT hr = eventGen_->GetEvent(MF_EVENT_FLAG_NO_WAIT, &ev);
            if (SUCCEEDED(hr) && ev) break;
            if (hr != MF_E_NO_EVENTS_AVAILABLE) return false;
            if (waitMs == 0 || nowUs() >= deadlineUs) return false;
            Sleep(1);
        }

        MediaEventType evType = MEUnknown;
        ev->GetType(&evType);

        if (evType == METransformNeedInput) {
            ++pendingNeedInput_;
            return true;
        }
        if (evType == METransformHaveOutput) {
            DecodedFrameInfo tmp;
            bool changed = false;
            if (pullOneOutput(tmp, changed) && outFrame && gotFrame) {
                *outFrame = std::move(tmp);
                *gotFrame = true;
            }
            return true;
        }
        if (evType == MEError) {
            return false;
        }
        return true;
    }

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> ctx_;
    ComPtr<IMFDXGIDeviceManager> dxgiMgr_;
    ComPtr<IMFTransform> mft_;
    ComPtr<IMFMediaEventGenerator> eventGen_;

    ComPtr<ID3D11Texture2D> privateNv12_[2];
    int privateIdx_ = 0;
    UINT privateW_ = 0;
    UINT privateH_ = 0;
    DXGI_FORMAT privateFmt_ = DXGI_FORMAT_UNKNOWN;

    std::string codec_;
    int width_ = 1920;
    int height_ = 1080;
    int cropX_ = 0;
    int cropY_ = 0;
    int displayWidth_ = 1920;
    int displayHeight_ = 1080;
    bool fullRange_ = false;
    bool bt601_ = false;
    bool isAsync_ = false;
    bool isHardware_ = false;
    bool d3dAware_ = false;
    bool d3dBound_ = false;
    bool lowLatencyOk_ = false;
    bool mfLowLatOk_ = false;
    HRESULT lowLatHr_ = E_FAIL;
    int pendingNeedInput_ = 0;
    uint64_t inputCount_ = 0;
    uint64_t outputCount_ = 0;
    std::vector<PtsEntry> inFlightPts_;
};
