#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <objbase.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#ifndef AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
#define AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM 0x80000000u
#endif
#ifndef AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY
#define AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY 0x08000000u
#endif

using Microsoft::WRL::ComPtr;

// Ultra-low-latency shared-mode WASAPI audio renderer for uncompressed 48 kHz stereo s16le PCM.
// Runs on its own event-driven thread; pushPcm() is non-blocking (~1 us) and drops oldest samples
// if the ~80 ms ring buffer overflows so audio never drifts behind video.
class MacAudioPlayer {
public:
    MacAudioPlayer() = default;
    ~MacAudioPlayer() { stop(); }

    void start(int sampleRate = 48000, int channels = 2) {
        if (sampleRate <= 0) sampleRate = 48000;
        if (channels <= 0) channels = 2;

        if (running_.load() && sampleRate_ == sampleRate && channels_ == channels) {
            return;
        }
        stop();

        sampleRate_ = sampleRate;
        channels_ = channels;
        frameBytes_ = static_cast<size_t>(channels_) * sizeof(int16_t);

        // ~80 ms max ring buffer (aligned to whole frames) so audio never drifts behind video
        size_t maxFrames = static_cast<size_t>(sampleRate_) * 80 / 1000;
        if (maxFrames < 480) maxFrames = 480;
        ringCap_ = maxFrames * frameBytes_;
        {
            std::lock_guard<std::mutex> lk(ringMu_);
            ring_.assign(ringCap_, 0);
            ringRead_ = 0;
            ringWrite_ = 0;
            ringSize_ = 0;
        }

        running_.store(true);
        thread_ = std::thread([this] { run(); });
    }

    void stop() {
        if (running_.exchange(false)) {
            if (thread_.joinable()) thread_.join();
        }
        std::lock_guard<std::mutex> lk(ringMu_);
        ringRead_ = 0;
        ringWrite_ = 0;
        ringSize_ = 0;
    }

    bool isRunning() const { return running_.load(); }

    // Non-blocking push called from network reader thread. Drops oldest frames on overflow.
    void pushPcm(const uint8_t* data, size_t len) {
        if (!running_.load(std::memory_order_relaxed) || !data || len < frameBytes_) return;
        // Align to whole stereo frames
        len -= (len % frameBytes_);

        std::lock_guard<std::mutex> lk(ringMu_);
        if (ringCap_ == 0) return;

        // If incoming chunk alone exceeds ring capacity, keep only its newest tail
        if (len >= ringCap_) {
            data += (len - ringCap_);
            len = ringCap_;
            memcpy(ring_.data(), data, len);
            ringRead_ = 0;
            ringWrite_ = 0;
            ringSize_ = ringCap_;
            return;
        }

        // Drop oldest frames if adding len would overflow (~80 ms cap)
        size_t overflow = (ringSize_ + len > ringCap_) ? (ringSize_ + len - ringCap_) : 0;
        if (overflow > 0) {
            overflow = ((overflow + frameBytes_ - 1) / frameBytes_) * frameBytes_;
            if (overflow > ringSize_) overflow = ringSize_;
            ringRead_ = (ringRead_ + overflow) % ringCap_;
            ringSize_ -= overflow;
        }

        size_t first = std::min(len, ringCap_ - ringWrite_);
        memcpy(ring_.data() + ringWrite_, data, first);
        size_t second = len - first;
        if (second > 0) {
            memcpy(ring_.data(), data + first, second);
        }
        ringWrite_ = (ringWrite_ + len) % ringCap_;
        ringSize_ += len;
    }

private:
    size_t popPcm(uint8_t* dst, size_t wantBytes) {
        std::lock_guard<std::mutex> lk(ringMu_);
        size_t take = std::min(wantBytes, ringSize_);
        take -= (take % frameBytes_);
        if (take == 0) return 0;

        size_t first = std::min(take, ringCap_ - ringRead_);
        memcpy(dst, ring_.data() + ringRead_, first);
        size_t second = take - first;
        if (second > 0) {
            memcpy(dst + first, ring_.data(), second);
        }
        ringRead_ = (ringRead_ + take) % ringCap_;
        ringSize_ -= take;
        return take;
    }

    static bool isFloatFormat(const WAVEFORMATEX* wf) {
        if (!wf) return false;
        if (wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT && wf->wBitsPerSample == 32) return true;
        if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE && wf->cbSize >= 22) {
            const auto* wfe = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(wf);
            static const GUID kFloatSub = {
                0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}
            };
            return (wfe->SubFormat == kFloatSub) && (wf->wBitsPerSample == 32);
        }
        return false;
    }

    static bool isPcm16Format(const WAVEFORMATEX* wf) {
        if (!wf) return false;
        if (wf->wFormatTag == WAVE_FORMAT_PCM && wf->wBitsPerSample == 16) return true;
        if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE && wf->cbSize >= 22) {
            const auto* wfe = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(wf);
            static const GUID kPcmSub = {
                0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}
            };
            return (wfe->SubFormat == kPcmSub) && (wf->wBitsPerSample == 16);
        }
        return false;
    }

    void run() {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);

        ComPtr<IMMDeviceEnumerator> enumerator;
        ComPtr<IMMDevice> device;
        ComPtr<IAudioClient> client;
        ComPtr<IAudioRenderClient> render;
        HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);

        static const CLSID kClsidMMDeviceEnumerator = {
            0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}
        };
        static const IID kIidIMMDeviceEnumerator = {
            0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}
        };
        static const IID kIidIAudioClient = {
            0x1CB9AD4C, 0xDBFA, 0x4c32, {0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2}
        };
        static const IID kIidIAudioRenderClient = {
            0xF294ACFC, 0x3146, 0x4483, {0xA7, 0xBF, 0xAD, 0xDC, 0xA7, 0xC2, 0x60, 0xE2}
        };

        HRESULT hr = CoCreateInstance(kClsidMMDeviceEnumerator, nullptr, CLSCTX_ALL,
                                      kIidIMMDeviceEnumerator, reinterpret_cast<void**>(enumerator.GetAddressOf()));
        if (FAILED(hr) || !ev) {
            if (ev) CloseHandle(ev);
            CoUninitialize();
            return;
        }

        hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
        if (FAILED(hr) || !device) {
            CloseHandle(ev);
            CoUninitialize();
            return;
        }

        hr = device->Activate(kIidIAudioClient, CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.GetAddressOf()));
        if (FAILED(hr) || !client) {
            CloseHandle(ev);
            CoUninitialize();
            return;
        }

        WAVEFORMATEX* mixFmt = nullptr;
        hr = client->GetMixFormat(&mixFmt);
        if (FAILED(hr) || !mixFmt) {
            CloseHandle(ev);
            CoUninitialize();
            return;
        }

        bool directConvert = false;
        bool mixIsFloat = isFloatFormat(mixFmt);
        bool mixIsS16 = isPcm16Format(mixFmt);
        int outChannels = mixFmt->nChannels;

        const REFERENCE_TIME bufferDuration = 400000; // 40 ms shared-mode buffer

        if (static_cast<int>(mixFmt->nSamplesPerSec) == sampleRate_ && outChannels >= channels_ && (mixIsFloat || mixIsS16)) {
            directConvert = true;
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                    bufferDuration, 0, mixFmt, nullptr);
        } else {
            // Let Windows WASAPI handle sample-rate/channel conversion automatically
            WAVEFORMATEX want{};
            want.wFormatTag = WAVE_FORMAT_PCM;
            want.nChannels = static_cast<WORD>(channels_);
            want.nSamplesPerSec = static_cast<DWORD>(sampleRate_);
            want.wBitsPerSample = 16;
            want.nBlockAlign = static_cast<WORD>(channels_ * 2);
            want.nAvgBytesPerSec = want.nSamplesPerSec * want.nBlockAlign;
            want.cbSize = 0;
            directConvert = false;
            outChannels = channels_;
            mixIsFloat = false;
            mixIsS16 = true;
            hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                    AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                                        AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                        AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                    bufferDuration, 0, &want, nullptr);
        }
        CoTaskMemFree(mixFmt);

        if (FAILED(hr)) {
            CloseHandle(ev);
            CoUninitialize();
            return;
        }

        client->SetEventHandle(ev);
        UINT32 bufFrames = 0;
        if (FAILED(client->GetBufferSize(&bufFrames)) ||
            FAILED(client->GetService(kIidIAudioRenderClient, reinterpret_cast<void**>(render.GetAddressOf())))) {
            CloseHandle(ev);
            CoUninitialize();
            return;
        }

        std::vector<uint8_t> tmp(static_cast<size_t>(bufFrames) * frameBytes_);
        client->Start();

        while (running_.load()) {
            DWORD wr = WaitForSingleObject(ev, 20);
            if (!running_.load()) break;
            if (wr != WAIT_OBJECT_0 && wr != WAIT_TIMEOUT) break;

            UINT32 padding = 0;
            if (FAILED(client->GetCurrentPadding(&padding))) break;
            if (padding >= bufFrames) continue;

            UINT32 avail = bufFrames - padding;
            BYTE* outBuf = nullptr;
            if (FAILED(render->GetBuffer(avail, &outBuf)) || !outBuf) continue;

            size_t wantBytes = static_cast<size_t>(avail) * frameBytes_;
            if (tmp.size() < wantBytes) tmp.resize(wantBytes);
            size_t gotBytes = popPcm(tmp.data(), wantBytes);
            size_t gotFrames = gotBytes / frameBytes_;

            if (!directConvert || (mixIsS16 && outChannels == channels_)) {
                if (gotBytes > 0) memcpy(outBuf, tmp.data(), gotBytes);
                if (gotBytes < wantBytes) memset(outBuf + gotBytes, 0, wantBytes - gotBytes);
            } else if (mixIsFloat) {
                float* fOut = reinterpret_cast<float*>(outBuf);
                const int16_t* sIn = reinterpret_cast<const int16_t*>(tmp.data());
                constexpr float kInv = 1.0f / 32768.0f;
                for (size_t i = 0; i < gotFrames; ++i) {
                    for (int c = 0; c < outChannels; ++c) {
                        int srcC = (c < channels_) ? c : 0;
                        fOut[i * outChannels + c] = static_cast<float>(sIn[i * channels_ + srcC]) * kInv;
                    }
                }
                if (gotFrames < avail) {
                    memset(fOut + gotFrames * outChannels, 0,
                           static_cast<size_t>(avail - gotFrames) * outChannels * sizeof(float));
                }
            } else if (mixIsS16) {
                int16_t* sOut = reinterpret_cast<int16_t*>(outBuf);
                const int16_t* sIn = reinterpret_cast<const int16_t*>(tmp.data());
                for (size_t i = 0; i < gotFrames; ++i) {
                    for (int c = 0; c < outChannels; ++c) {
                        int srcC = (c < channels_) ? c : 0;
                        sOut[i * outChannels + c] = sIn[i * channels_ + srcC];
                    }
                }
                if (gotFrames < avail) {
                    memset(sOut + gotFrames * outChannels, 0,
                           static_cast<size_t>(avail - gotFrames) * outChannels * sizeof(int16_t));
                }
            }

            render->ReleaseBuffer(avail, gotFrames == 0 ? AUDCLNT_BUFFERFLAGS_SILENT : 0);
        }

        client->Stop();
        CloseHandle(ev);
        CoUninitialize();
    }

    int sampleRate_ = 48000;
    int channels_ = 2;
    size_t frameBytes_ = 4;
    size_t ringCap_ = 0;

    std::mutex ringMu_;
    std::vector<uint8_t> ring_;
    size_t ringRead_ = 0;
    size_t ringWrite_ = 0;
    size_t ringSize_ = 0;

    std::atomic<bool> running_{false};
    std::thread thread_;
};
