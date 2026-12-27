#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <d3d11.h>
#include <d3d11_4.h>
#include <dxgi1_5.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "decoder.h"

using Microsoft::WRL::ComPtr;

struct VideoRect {
    float x = 0.0f;
    float y = 0.0f;
    float w = 1.0f;
    float h = 1.0f;
};

class D3D11Renderer {
public:
    D3D11Renderer() = default;
    ~D3D11Renderer() { shutdown(); }

    bool init(HWND hwnd, std::string& outGpuName, std::string& outErr) {
        hwnd_ = hwnd;

        UINT createFlags = D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
        D3D_FEATURE_LEVEL actual{};

        HRESULT hr = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, createFlags,
            levels, 2, D3D11_SDK_VERSION, &device_, &actual, &ctx_);
        if (FAILED(hr)) {
            createFlags = D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
            hr = D3D11CreateDevice(
                nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, createFlags,
                levels, 2, D3D11_SDK_VERSION, &device_, &actual, &ctx_);
        }
        if (FAILED(hr)) {
            outErr = "D3D11CreateDevice failed";
            return false;
        }

        // Enable multithread protection because MF decoder thread shares ID3D11Device/Context
        ComPtr<ID3D10Multithread> mt;
        if (SUCCEEDED(device_.As(&mt)) && mt) {
            mt->SetMultithreadProtected(TRUE);
        }

        // Query DXGI adapter name for diagnostics
        ComPtr<IDXGIDevice> dxgiDev;
        ComPtr<IDXGIAdapter> adapter;
        ComPtr<IDXGIFactory2> factory;
        if (FAILED(device_.As(&dxgiDev)) || FAILED(dxgiDev->GetAdapter(&adapter)) ||
            FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) {
            outErr = "Failed to get DXGI factory";
            return false;
        }

        DXGI_ADAPTER_DESC adesc{};
        if (SUCCEEDED(adapter->GetDesc(&adesc))) {
            int n = WideCharToMultiByte(CP_UTF8, 0, adesc.Description, -1, nullptr, 0, nullptr, nullptr);
            if (n > 1) {
                outGpuName.resize(n - 1);
                WideCharToMultiByte(CP_UTF8, 0, adesc.Description, -1, &outGpuName[0], n, nullptr, nullptr);
            }
        }

        // Check tearing support for ultra-low-latency Present(0, DXGI_PRESENT_ALLOW_TEARING)
        ComPtr<IDXGIFactory5> factory5;
        if (SUCCEEDED(factory.As(&factory5)) && factory5) {
            BOOL allowTearing = FALSE;
            if (SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allowTearing, sizeof(allowTearing)))) {
                tearingSupported_ = (allowTearing == TRUE);
            }
        }

        RECT rc{};
        GetClientRect(hwnd_, &rc);
        swapW_ = std::max<UINT>(1, rc.right - rc.left);
        swapH_ = std::max<UINT>(1, rc.bottom - rc.top);

        DXGI_SWAP_CHAIN_DESC1 scd{};
        scd.Width = swapW_;
        scd.Height = swapH_;
        scd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        scd.SampleDesc.Count = 1;
        scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        scd.BufferCount = 2;
        scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        scd.Scaling = DXGI_SCALING_STRETCH;
        scd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        scd.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT |
                    (tearingSupported_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);

        hr = factory->CreateSwapChainForHwnd(device_.Get(), hwnd_, &scd, nullptr, nullptr, &swapChain_);
        if (FAILED(hr)) {
            scd.Flags = tearingSupported_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
            hr = factory->CreateSwapChainForHwnd(device_.Get(), hwnd_, &scd, nullptr, nullptr, &swapChain_);
        }
        if (FAILED(hr)) {
            outErr = "CreateSwapChainForHwnd (FLIP_DISCARD) failed";
            return false;
        }

        factory->MakeWindowAssociation(hwnd_, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);

        // Enforce maximum frame latency = 1 for immediate presentation
        ComPtr<IDXGISwapChain2> sc2;
        if (SUCCEEDED(swapChain_.As(&sc2)) && sc2) {
            sc2->SetMaximumFrameLatency(1);
            waitableObj_ = sc2->GetFrameLatencyWaitableObject();
        }

        if (!createBackbufferRtv()) {
            outErr = "Failed to create backbuffer RTV";
            return false;
        }
        if (!createShadersAndStates(outErr)) {
            return false;
        }

        return true;
    }

    void shutdown() {
        if (bannerFont_) { DeleteObject(bannerFont_); bannerFont_ = nullptr; }
        if (statsFont_)  { DeleteObject(statsFont_);  statsFont_ = nullptr; }
        lastLine1_.clear();
        lastLine2_.clear();
        overlayTex_.Reset();
        overlaySrv_.Reset();
        cpuUploadTex_.Reset();
        ySrv_.Reset();
        uvSrv_.Reset();
        cachedNv12_.Reset();
        rtv_.Reset();
        if (waitableObj_) {
            CloseHandle(waitableObj_);
            waitableObj_ = nullptr;
        }
        swapChain_.Reset();
        ctx_.Reset();
        device_.Reset();
    }

    ID3D11Device* device() const { return device_.Get(); }
    ID3D11DeviceContext* context() const { return ctx_.Get(); }

    void resize(UINT w, UINT h) {
        w = std::max<UINT>(1, w);
        h = std::max<UINT>(1, h);
        if (!swapChain_ || (w == swapW_ && h == swapH_)) return;
        swapW_ = w;
        swapH_ = h;
        rtv_.Reset();
        UINT flags = (waitableObj_ ? DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT : 0) |
                     (tearingSupported_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
        if (SUCCEEDED(swapChain_->ResizeBuffers(0, swapW_, swapH_, DXGI_FORMAT_UNKNOWN, flags))) {
            createBackbufferRtv();
        }
    }

    VideoRect computeContentRect(int videoW, int videoH) const {
        VideoRect r{0.0f, 0.0f, static_cast<float>(swapW_), static_cast<float>(swapH_)};
        if (videoW <= 0 || videoH <= 0 || swapW_ == 0 || swapH_ == 0) return r;
        float winAspect = static_cast<float>(swapW_) / static_cast<float>(swapH_);
        float vidAspect = static_cast<float>(videoW) / static_cast<float>(videoH);
        if (winAspect > vidAspect) {
            // Pillarbox left/right
            r.h = static_cast<float>(swapH_);
            r.w = r.h * vidAspect;
            r.x = (static_cast<float>(swapW_) - r.w) * 0.5f;
            r.y = 0.0f;
        } else {
            // Letterbox top/bottom
            r.w = static_cast<float>(swapW_);
            r.h = r.w / vidAspect;
            r.x = 0.0f;
            r.y = (static_cast<float>(swapH_) - r.h) * 0.5f;
        }
        return r;
    }

    // Updates the GPU NV12 texture/SRVs from a decoded frame (zero-copy when gpuZeroCopy == true)
    bool uploadFrame(const DecodedFrameInfo& frame) {
        if (frame.gpuZeroCopy && frame.nv12Texture) {
            if (!ensureNv12Srvs(frame.nv12Texture.Get())) return false;
            lastFrameW_ = frame.displayWidth;
            lastFrameH_ = frame.displayHeight;
            codedW_ = frame.codedWidth;
            codedH_ = frame.codedHeight;
            cropX_ = frame.cropX;
            cropY_ = frame.cropY;
            fullRange_ = frame.fullRange;
            bt601_ = frame.bt601;
            hasVideo_ = true;
            return true;
        }

        if (!frame.cpuNv12.empty() && frame.codedWidth > 0 && frame.codedHeight > 0) {
            if (!ensureCpuNv12Texture(frame.codedWidth, frame.codedHeight)) return false;
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (FAILED(ctx_->Map(cpuUploadTex_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                return false;
            }
            int h = frame.codedHeight;
            int rowsY = h;
            int rowsUV = h / 2;
            int srcPitch = frame.cpuStride > 0 ? frame.cpuStride : frame.codedWidth;
            int copyW = std::min(srcPitch, static_cast<int>(mapped.RowPitch));
            const uint8_t* srcY = frame.cpuNv12.data();
            uint8_t* dstY = static_cast<uint8_t*>(mapped.pData);
            for (int r = 0; r < rowsY; ++r) {
                memcpy(dstY + r * mapped.RowPitch, srcY + r * srcPitch, copyW);
            }
            const uint8_t* srcUV = srcY + static_cast<size_t>(srcPitch) * rowsY;
            uint8_t* dstUV = dstY + static_cast<size_t>(mapped.RowPitch) * rowsY;
            for (int r = 0; r < rowsUV; ++r) {
                if (static_cast<size_t>(r + 1) * srcPitch <= frame.cpuNv12.size() - static_cast<size_t>(srcPitch) * rowsY) {
                    memcpy(dstUV + r * mapped.RowPitch, srcUV + r * srcPitch, copyW);
                }
            }
            ctx_->Unmap(cpuUploadTex_.Get(), 0);
            if (!ensureNv12Srvs(cpuUploadTex_.Get())) return false;
            lastFrameW_ = frame.displayWidth;
            lastFrameH_ = frame.displayHeight;
            codedW_ = frame.codedWidth;
            codedH_ = frame.codedHeight;
            cropX_ = frame.cropX;
            cropY_ = frame.cropY;
            fullRange_ = frame.fullRange;
            bt601_ = frame.bt601;
            hasVideo_ = true;
            return true;
        }
        return false;
    }

    // Updates the small RGBA stats/banner overlay rendered via GDI DIB -> D3D11 texture (cached fonts + skip unchanged)
    void setOverlayText(const std::wstring& line1, const std::wstring& line2, bool isBanner) {
        if (line1.empty() && line2.empty()) {
            overlayVisible_ = false;
            lastLine1_.clear();
            lastLine2_.clear();
            return;
        }
        if (overlayVisible_ && isBanner == lastIsBanner_ && line1 == lastLine1_ && line2 == lastLine2_) {
            return;
        }
        lastLine1_ = line1;
        lastLine2_ = line2;
        lastIsBanner_ = isBanner;

        int padX = 14;
        int padY = 8;
        HDC screenDc = GetDC(nullptr);
        HDC memDc = CreateCompatibleDC(screenDc);

        if (!bannerFont_) {
            bannerFont_ = CreateFontW(
                -16, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_MODERN, L"Segoe UI");
        }
        if (!statsFont_) {
            statsFont_ = CreateFontW(
                -13, 0, 0, 0, FW_MEDIUM, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_MODERN, L"Consolas");
        }
        HFONT font = isBanner ? bannerFont_ : statsFont_;
        HGDIOBJ oldFont = SelectObject(memDc, font);

        SIZE sz1{}, sz2{};
        GetTextExtentPoint32W(memDc, line1.c_str(), static_cast<int>(line1.size()), &sz1);
        if (!line2.empty()) {
            GetTextExtentPoint32W(memDc, line2.c_str(), static_cast<int>(line2.size()), &sz2);
        }

        int w = std::max(sz1.cx, sz2.cx) + padX * 2;
        int h = sz1.cy + (line2.empty() ? 0 : (sz2.cy + 4)) + padY * 2;
        w = std::max(64, std::min(w, 1600));
        h = std::max(28, std::min(h, 160));

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h; // top-down
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* bits = nullptr;
        HBITMAP dib = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (dib && bits) {
            HGDIOBJ oldBmp = SelectObject(memDc, dib);
            uint32_t* px = static_cast<uint32_t*>(bits);
            uint32_t bg = isBanner ? 0xD82A1616u : 0xB810141Au; // ARGB
            for (int i = 0; i < w * h; ++i) px[i] = bg;

            // Subtle border
            uint32_t border = isBanner ? 0xE0C84848u : 0x60FFFFFFu;
            for (int x = 0; x < w; ++x) {
                px[x] = border;
                px[(h - 1) * w + x] = border;
            }
            for (int y = 0; y < h; ++y) {
                px[y * w] = border;
                px[y * w + (w - 1)] = border;
            }

            SetBkMode(memDc, TRANSPARENT);
            SetTextColor(memDc, isBanner ? RGB(255, 225, 220) : RGB(228, 240, 252));
            TextOutW(memDc, padX, padY, line1.c_str(), static_cast<int>(line1.size()));
            if (!line2.empty()) {
                SetTextColor(memDc, RGB(175, 195, 215));
                TextOutW(memDc, padX, padY + sz1.cy + 4, line2.c_str(), static_cast<int>(line2.size()));
            }

            // Force crisp alpha on text pixels (GDI leaves alpha byte 0 for drawn pixels)
            for (int i = 0; i < w * h; ++i) {
                uint32_t v = px[i];
                if ((v & 0xFF000000u) == 0) {
                    px[i] = v | 0xFF000000u;
                }
            }

            // Upload to D3D11 texture
            if (!overlayTex_ || overlayW_ != w || overlayH_ != h) {
                overlayTex_.Reset();
                overlaySrv_.Reset();
                D3D11_TEXTURE2D_DESC td{};
                td.Width = static_cast<UINT>(w);
                td.Height = static_cast<UINT>(h);
                td.MipLevels = 1;
                td.ArraySize = 1;
                td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                td.SampleDesc.Count = 1;
                td.Usage = D3D11_USAGE_DYNAMIC;
                td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
                if (SUCCEEDED(device_->CreateTexture2D(&td, nullptr, &overlayTex_))) {
                    device_->CreateShaderResourceView(overlayTex_.Get(), nullptr, &overlaySrv_);
                    overlayW_ = w;
                    overlayH_ = h;
                }
            }

            if (overlayTex_) {
                D3D11_MAPPED_SUBRESOURCE mapped{};
                if (SUCCEEDED(ctx_->Map(overlayTex_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                    for (int y = 0; y < h; ++y) {
                        memcpy(static_cast<uint8_t*>(mapped.pData) + y * mapped.RowPitch,
                               reinterpret_cast<const uint8_t*>(px + y * w),
                               static_cast<size_t>(w) * 4);
                    }
                    ctx_->Unmap(overlayTex_.Get(), 0);
                    overlayVisible_ = true;
                    overlayIsBanner_ = isBanner;
                }
            }

            SelectObject(memDc, oldBmp);
            DeleteObject(dib);
        }

        SelectObject(memDc, oldFont);
        DeleteDC(memDc);
        ReleaseDC(nullptr, screenDc);
    }

    void renderAndPresent() {
        if (!rtv_ || !swapChain_) return;

        // Clear to pure black (covers letterbox bars)
        const float clearColor[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        ctx_->OMSetRenderTargets(1, rtv_.GetAddressOf(), nullptr);
        ctx_->ClearRenderTargetView(rtv_.Get(), clearColor);

        ctx_->IASetInputLayout(nullptr);
        ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
        ctx_->VSSetShader(vs_.Get(), nullptr, 0);
        ctx_->PSSetSamplers(0, 1, sampler_.GetAddressOf());

        // Pass 1: NV12 -> Rec.709 RGB video quad inside aspect-correct contentRect
        if (hasVideo_ && ySrv_ && uvSrv_) {
            VideoRect vr = computeContentRect(lastFrameW_, lastFrameH_);
            D3D11_VIEWPORT vp{vr.x, vr.y, vr.w, vr.h, 0.0f, 1.0f};
            ctx_->RSSetViewports(1, &vp);

            // Compute UV crop rectangle for padded decode surfaces (e.g. 1920x1088 -> 1920x1080)
            float invW = codedW_ > 0 ? 1.0f / static_cast<float>(codedW_) : 1.0f;
            float invH = codedH_ > 0 ? 1.0f / static_cast<float>(codedH_) : 1.0f;
            CbData cb{};
            cb.uvOffset[0] = static_cast<float>(cropX_) * invW;
            cb.uvOffset[1] = static_cast<float>(cropY_) * invH;
            cb.uvScale[0]  = static_cast<float>(lastFrameW_) * invW;
            cb.uvScale[1]  = static_cast<float>(lastFrameH_) * invH;
            cb.flags[0]    = fullRange_ ? 1.0f : 0.0f;
            cb.flags[1]    = bt601_ ? 1.0f : 0.0f;

            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(ctx_->Map(cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                memcpy(mapped.pData, &cb, sizeof(cb));
                ctx_->Unmap(cb_.Get(), 0);
            }

            ctx_->VSSetConstantBuffers(0, 1, cb_.GetAddressOf());
            ctx_->PSSetConstantBuffers(0, 1, cb_.GetAddressOf());
            ID3D11ShaderResourceView* srvs[2] = { ySrv_.Get(), uvSrv_.Get() };
            ctx_->PSSetShaderResources(0, 2, srvs);
            ctx_->PSSetShader(psNv12_.Get(), nullptr, 0);
            ctx_->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
            ctx_->Draw(4, 0);

            ID3D11ShaderResourceView* nullSrvs[2] = { nullptr, nullptr };
            ctx_->PSSetShaderResources(0, 2, nullSrvs);
        }

        // Pass 2: Subtle stats / status overlay
        if (overlayVisible_ && overlaySrv_) {
            float ox = overlayIsBanner_
                ? (static_cast<float>(swapW_) - static_cast<float>(overlayW_)) * 0.5f
                : 12.0f;
            float oy = overlayIsBanner_ ? 24.0f : 12.0f;
            D3D11_VIEWPORT ovp{ox, oy, static_cast<float>(overlayW_), static_cast<float>(overlayH_), 0.0f, 1.0f};
            ctx_->RSSetViewports(1, &ovp);

            CbData cb{};
            cb.uvOffset[0] = 0.0f;
            cb.uvOffset[1] = 0.0f;
            cb.uvScale[0]  = 1.0f;
            cb.uvScale[1]  = 1.0f;
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(ctx_->Map(cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
                memcpy(mapped.pData, &cb, sizeof(cb));
                ctx_->Unmap(cb_.Get(), 0);
            }

            ctx_->VSSetConstantBuffers(0, 1, cb_.GetAddressOf());
            ctx_->PSSetConstantBuffers(0, 1, cb_.GetAddressOf());
            ctx_->PSSetShaderResources(0, 1, overlaySrv_.GetAddressOf());
            ctx_->PSSetShader(psOverlay_.Get(), nullptr, 0);
            float blendFactor[4] = {0, 0, 0, 0};
            ctx_->OMSetBlendState(blendAlpha_.Get(), blendFactor, 0xFFFFFFFF);
            ctx_->Draw(4, 0);

            ID3D11ShaderResourceView* nullSrv[1] = { nullptr };
            ctx_->PSSetShaderResources(0, 1, nullSrv);
        }

        // Avoid queueing frames in DWM when tearing isn't supported
        if (!tearingSupported_ && waitableObj_) {
            WaitForSingleObjectEx(waitableObj_, 1, TRUE);
        }

        // Present immediately (zero vsync wait, tearing allowed when supported)
        UINT presentFlags = tearingSupported_ ? DXGI_PRESENT_ALLOW_TEARING : 0;
        HRESULT hr = swapChain_->Present(0, presentFlags);
        if (FAILED(hr) && presentFlags != 0) {
            swapChain_->Present(0, 0);
        }
    }

    int lastVideoW() const { return lastFrameW_; }
    int lastVideoH() const { return lastFrameH_; }

private:
    struct CbData {
        float uvOffset[2];
        float uvScale[2];
        float flags[4]; // x: fullRange, y: bt601
    };

    bool createBackbufferRtv() {
        ComPtr<ID3D11Texture2D> backbuf;
        if (FAILED(swapChain_->GetBuffer(0, IID_PPV_ARGS(&backbuf)))) return false;
        return SUCCEEDED(device_->CreateRenderTargetView(backbuf.Get(), nullptr, &rtv_));
    }

    bool ensureCpuNv12Texture(int w, int h) {
        if (cpuUploadTex_ && cpuW_ == w && cpuH_ == h) return true;
        cpuUploadTex_.Reset();
        cachedNv12_.Reset();
        ySrv_.Reset();
        uvSrv_.Reset();
        D3D11_TEXTURE2D_DESC td{};
        td.Width = static_cast<UINT>(w);
        td.Height = static_cast<UINT>(h);
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_NV12;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DYNAMIC;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(device_->CreateTexture2D(&td, nullptr, &cpuUploadTex_))) return false;
        cpuW_ = w;
        cpuH_ = h;
        return true;
    }

    bool ensureNv12Srvs(ID3D11Texture2D* tex) {
        if (cachedNv12_.Get() == tex && ySrv_ && uvSrv_) return true;
        ySrv_.Reset();
        uvSrv_.Reset();
        cachedNv12_ = tex;

        D3D11_SHADER_RESOURCE_VIEW_DESC yDesc{};
        yDesc.Format = DXGI_FORMAT_R8_UNORM;
        yDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        yDesc.Texture2D.MipLevels = 1;
        if (FAILED(device_->CreateShaderResourceView(tex, &yDesc, &ySrv_))) return false;

        D3D11_SHADER_RESOURCE_VIEW_DESC uvDesc{};
        uvDesc.Format = DXGI_FORMAT_R8G8_UNORM;
        uvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        uvDesc.Texture2D.MipLevels = 1;
        if (FAILED(device_->CreateShaderResourceView(tex, &uvDesc, &uvSrv_))) return false;

        return true;
    }

    bool createShadersAndStates(std::string& outErr) {
        static const char* kVsSrc = R"(
cbuffer CB : register(b0) {
    float2 uvOffset;
    float2 uvScale;
    float4 flags;
};
struct VSOut {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};
VSOut main(uint id : SV_VertexID) {
    float2 p = float2((id & 1) ? 1.0 : -1.0, (id & 2) ? -1.0 : 1.0);
    float2 t = float2((id & 1) ? 1.0 : 0.0,  (id & 2) ? 1.0 : 0.0);
    VSOut o;
    o.pos = float4(p, 0.0, 1.0);
    o.uv = uvOffset + t * uvScale;
    return o;
}
)";

        static const char* kPsNv12Src = R"(
cbuffer CB : register(b0) {
    float2 uvOffset;
    float2 uvScale;
    float4 flags; // x: fullRange (0/1), y: bt601 (0/1)
};
Texture2D<float>  texY  : register(t0);
Texture2D<float2> texUV : register(t1);
SamplerState samp : register(s0);

float4 main(float4 pos : SV_POSITION, float2 uv : TEXCOORD0) : SV_Target {
    float y = texY.Sample(samp, uv);
    float2 c = texUV.Sample(samp, uv);

    float fullRange = flags.x;
    float is601 = flags.y;

    float Y, Cb, Cr;
    if (fullRange > 0.5) {
        Y  = y;
        Cb = c.x - 0.5;
        Cr = c.y - 0.5;
    } else {
        // Rec.709 / Rec.601 studio (limited) range: Y [16..235], C [16..240]
        Y  = (y - 16.0 / 255.0) * (255.0 / 219.0);
        Cb = (c.x - 128.0 / 255.0) * (255.0 / 224.0);
        Cr = (c.y - 128.0 / 255.0) * (255.0 / 224.0);
    }

    float3 rgb;
    if (is601 > 0.5) {
        // BT.601
        rgb.r = Y + 1.40200 * Cr;
        rgb.g = Y - 0.34414 * Cb - 0.71414 * Cr;
        rgb.b = Y + 1.77200 * Cb;
    } else {
        // BT.709
        rgb.r = Y + 1.57480 * Cr;
        rgb.g = Y - 0.18732 * Cb - 0.46812 * Cr;
        rgb.b = Y + 1.85560 * Cb;
    }

    return float4(saturate(rgb), 1.0);
}
)";

        static const char* kPsOverlaySrc = R"(
Texture2D<float4> tex : register(t0);
SamplerState samp : register(s0);
float4 main(float4 pos : SV_POSITION, float2 uv : TEXCOORD0) : SV_Target {
    return tex.Sample(samp, uv);
}
)";

        ComPtr<ID3DBlob> vsBlob, psNv12Blob, psOvBlob, errBlob;
        if (FAILED(D3DCompile(kVsSrc, strlen(kVsSrc), nullptr, nullptr, nullptr, "main", "vs_5_0", 0, 0, &vsBlob, &errBlob))) {
            outErr = "Failed to compile vertex shader";
            return false;
        }
        if (FAILED(D3DCompile(kPsNv12Src, strlen(kPsNv12Src), nullptr, nullptr, nullptr, "main", "ps_5_0", 0, 0, &psNv12Blob, &errBlob))) {
            outErr = "Failed to compile NV12 pixel shader";
            return false;
        }
        if (FAILED(D3DCompile(kPsOverlaySrc, strlen(kPsOverlaySrc), nullptr, nullptr, nullptr, "main", "ps_5_0", 0, 0, &psOvBlob, &errBlob))) {
            outErr = "Failed to compile overlay pixel shader";
            return false;
        }

        if (FAILED(device_->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vs_)) ||
            FAILED(device_->CreatePixelShader(psNv12Blob->GetBufferPointer(), psNv12Blob->GetBufferSize(), nullptr, &psNv12_)) ||
            FAILED(device_->CreatePixelShader(psOvBlob->GetBufferPointer(), psOvBlob->GetBufferSize(), nullptr, &psOverlay_))) {
            outErr = "Failed to create shaders";
            return false;
        }

        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(device_->CreateSamplerState(&sd, &sampler_))) {
            outErr = "Failed to create sampler state";
            return false;
        }

        D3D11_BUFFER_DESC bd{};
        bd.ByteWidth = sizeof(CbData);
        bd.Usage = D3D11_USAGE_DYNAMIC;
        bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(device_->CreateBuffer(&bd, nullptr, &cb_))) {
            outErr = "Failed to create constant buffer";
            return false;
        }

        D3D11_BLEND_DESC bld{};
        bld.RenderTarget[0].BlendEnable = TRUE;
        bld.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
        bld.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        bld.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        bld.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        bld.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        bld.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        bld.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (FAILED(device_->CreateBlendState(&bld, &blendAlpha_))) {
            outErr = "Failed to create blend state";
            return false;
        }

        return true;
    }

    HWND hwnd_ = nullptr;
    UINT swapW_ = 1280;
    UINT swapH_ = 720;
    bool tearingSupported_ = false;
    HANDLE waitableObj_ = nullptr;

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> ctx_;
    ComPtr<IDXGISwapChain1> swapChain_;
    ComPtr<ID3D11RenderTargetView> rtv_;

    ComPtr<ID3D11VertexShader> vs_;
    ComPtr<ID3D11PixelShader> psNv12_;
    ComPtr<ID3D11PixelShader> psOverlay_;
    ComPtr<ID3D11SamplerState> sampler_;
    ComPtr<ID3D11Buffer> cb_;
    ComPtr<ID3D11BlendState> blendAlpha_;

    ComPtr<ID3D11Texture2D> cachedNv12_;
    ComPtr<ID3D11ShaderResourceView> ySrv_;
    ComPtr<ID3D11ShaderResourceView> uvSrv_;
    ComPtr<ID3D11Texture2D> cpuUploadTex_;
    int cpuW_ = 0;
    int cpuH_ = 0;

    ComPtr<ID3D11Texture2D> overlayTex_;
    ComPtr<ID3D11ShaderResourceView> overlaySrv_;
    int overlayW_ = 0;
    int overlayH_ = 0;
    bool overlayVisible_ = false;
    bool overlayIsBanner_ = false;
    HFONT bannerFont_ = nullptr;
    HFONT statsFont_ = nullptr;
    std::wstring lastLine1_;
    std::wstring lastLine2_;
    bool lastIsBanner_ = false;

    bool hasVideo_ = false;
    int lastFrameW_ = 1920;
    int lastFrameH_ = 1080;
    int codedW_ = 1920;
    int codedH_ = 1080;
    int cropX_ = 0;
    int cropY_ = 0;
    bool fullRange_ = false;
    bool bt601_ = false;
};
