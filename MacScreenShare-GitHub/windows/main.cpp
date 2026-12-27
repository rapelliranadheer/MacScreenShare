#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <shlobj.h>
#include <shellapi.h>
#include <mfapi.h>
#include <objbase.h>
#include <mmsystem.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "protocol.h"
#include "keymap.h"
#include "decoder.h"
#include "renderer.h"
#include "discovery.h"
#include "audio.h"

namespace {

constexpr UINT WM_APP_AUTH_FAILED    = WM_APP + 3;
constexpr UINT WM_APP_SET_CLIPBOARD  = WM_APP + 6;
constexpr UINT WM_APP_CURSOR_REFRESH = WM_APP + 7;

constexpr int IDC_HOST_EDIT      = 101;
constexpr int IDC_PIN_EDIT       = 102;
constexpr int IDC_CONNECT_BTN    = 103;
constexpr int IDC_STATUS_TEXT    = 104;
constexpr int IDC_DISCOVERY_LIST = 105;
constexpr int IDC_DISCOVERY_LBL  = 106;

// Saved config in %APPDATA%\MacScreenViewer\config.ini
std::wstring getConfigPath() {
    wchar_t appData[MAX_PATH]{};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, appData))) {
        std::wstring dir = std::wstring(appData) + L"\\MacScreenViewer";
        CreateDirectoryW(dir.c_str(), nullptr);
        return dir + L"\\config.ini";
    }
    return L"config.ini";
}

std::string loadSavedHost() {
    std::wstring path = getConfigPath();
    wchar_t buf[256]{};
    GetPrivateProfileStringW(L"Connection", L"Host", L"", buf, 256, path.c_str());
    int n = WideCharToMultiByte(CP_UTF8, 0, buf, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return "";
    std::string out(n - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, buf, -1, &out[0], n, nullptr, nullptr);
    return out;
}

void saveHost(const std::string& hostPort) {
    std::wstring path = getConfigPath();
    int n = MultiByteToWideChar(CP_UTF8, 0, hostPort.c_str(), -1, nullptr, 0);
    if (n <= 1) return;
    std::wstring w(n - 1, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, hostPort.c_str(), -1, &w[0], n);
    WritePrivateProfileStringW(L"Connection", L"Host", w.c_str(), path.c_str());
}

std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (n <= 1) return {};
    std::wstring out(n - 1, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &out[0], n);
    return out;
}

std::string wideToUtf8(const std::wstring& s) {
    if (s.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string out(n - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, &out[0], n, nullptr, nullptr);
    return out;
}

// --- Connection Dialog ---

struct ConnectParams {
    std::string hostPort;
    std::string pin;
    std::string initialError;
    bool accepted = false;
};

struct ConnectDlgState {
    ConnectParams* params = nullptr;
    HWND hostEdit = nullptr;
    HWND pinEdit = nullptr;
    HWND statusLbl = nullptr;
    HWND connectBtn = nullptr;
    HWND discoveryList = nullptr;
    HWND discoveryLbl = nullptr;
    discovery::MdnsBrowser mdns;
    std::vector<discovery::DiscoveredHost> discovered;
    HFONT titleFont = nullptr;
    HFONT bodyFont = nullptr;
    HBRUSH bgBrush = nullptr;
    HBRUSH editBrush = nullptr;
    bool done = false;
};

LRESULT CALLBACK ConnectDlgProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* st = reinterpret_cast<ConnectDlgState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            st = static_cast<ConnectDlgState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));

            BOOL dark = TRUE;
            DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));

            st->bgBrush = CreateSolidBrush(RGB(22, 24, 29));
            st->editBrush = CreateSolidBrush(RGB(34, 38, 46));
            st->titleFont = CreateFontW(-20, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                        CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
            st->bodyFont = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                       CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");

            auto makeLabel = [&](const wchar_t* text, int x, int y, int w, int h, HFONT f, int id = 0) {
                HWND lbl = CreateWindowExW(0, L"STATIC", text, WS_CHILD | WS_VISIBLE | SS_LEFT,
                                           x, y, w, h, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                           nullptr, nullptr);
                SendMessageW(lbl, WM_SETFONT, reinterpret_cast<WPARAM>(f), TRUE);
                return lbl;
            };

            makeLabel(L"Mac Screen Viewer", 28, 18, 340, 30, st->titleFont);
            st->discoveryLbl = makeLabel(L"Discovered Macs (Bonjour: scanning...)", 28, 54, 344, 18,
                                         st->bodyFont, IDC_DISCOVERY_LBL);
            st->discoveryList = CreateWindowExW(
                WS_EX_CLIENTEDGE, L"LISTBOX", nullptr,
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
                28, 76, 344, 60, hwnd, reinterpret_cast<HMENU>(IDC_DISCOVERY_LIST), nullptr, nullptr);
            SendMessageW(st->discoveryList, WM_SETFONT, reinterpret_cast<WPARAM>(st->bodyFont), TRUE);

            makeLabel(L"Host IP : Port (manual fallback)", 28, 146, 340, 20, st->bodyFont);

            st->hostEdit = CreateWindowExW(
                WS_EX_CLIENTEDGE, L"EDIT", utf8ToWide(st->params->hostPort).c_str(),
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                28, 170, 344, 32, hwnd, reinterpret_cast<HMENU>(IDC_HOST_EDIT), nullptr, nullptr);
            SendMessageW(st->hostEdit, WM_SETFONT, reinterpret_cast<WPARAM>(st->bodyFont), TRUE);
            SendMessageW(st->hostEdit, 0x1501 /* EM_SETCUEBANNER */, TRUE,
                         reinterpret_cast<LPARAM>(L"e.g. 192.168.1.100:8081"));

            makeLabel(L"6-Digit PIN (shown in Mac menu bar)", 28, 214, 340, 20, st->bodyFont);

            st->pinEdit = CreateWindowExW(
                WS_EX_CLIENTEDGE, L"EDIT", utf8ToWide(st->params->pin).c_str(),
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_NUMBER | ES_CENTER,
                28, 238, 344, 32, hwnd, reinterpret_cast<HMENU>(IDC_PIN_EDIT), nullptr, nullptr);
            SendMessageW(st->pinEdit, WM_SETFONT, reinterpret_cast<WPARAM>(st->bodyFont), TRUE);
            SendMessageW(st->pinEdit, EM_SETLIMITTEXT, 6, 0);

            st->statusLbl = makeLabel(utf8ToWide(st->params->initialError).c_str(),
                                      28, 278, 344, 22, st->bodyFont, IDC_STATUS_TEXT);

            st->connectBtn = CreateWindowExW(
                0, L"BUTTON", L"Connect",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                28, 308, 344, 38, hwnd, reinterpret_cast<HMENU>(IDC_CONNECT_BTN), nullptr, nullptr);
            SendMessageW(st->connectBtn, WM_SETFONT, reinterpret_cast<WPARAM>(st->bodyFont), TRUE);

            makeLabel(L"F11 Fullscreen  |  Ctrl+Shift+S Stats  |  RightCtrl+F11 Grab",
                      28, 356, 350, 18, st->bodyFont);

            st->mdns.start(hwnd);
            SetFocus(st->pinEdit);
            return 0;
        }
        case discovery::MdnsBrowser::kMsgUpdated: {
            if (!st) return 0;
            st->discovered = st->mdns.snapshot();
            SendMessageW(st->discoveryList, LB_RESETCONTENT, 0, 0);
            for (const auto& h : st->discovered) {
                std::string label = h.name + "  (" + h.hostPort() + ")";
                SendMessageW(st->discoveryList, LB_ADDSTRING, 0,
                             reinterpret_cast<LPARAM>(utf8ToWide(label).c_str()));
            }
            if (!st->discovered.empty()) {
                wchar_t hdr[96];
                swprintf(hdr, 96, L"Discovered Macs (%zu found — click to select):", st->discovered.size());
                SetWindowTextW(st->discoveryLbl, hdr);
            }
            return 0;
        }
        case WM_CTLCOLORSTATIC: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            HWND ctl = reinterpret_cast<HWND>(lParam);
            SetBkMode(hdc, TRANSPARENT);
            if (ctl == st->statusLbl) {
                SetTextColor(hdc, RGB(255, 120, 110));
            } else {
                SetTextColor(hdc, RGB(215, 222, 232));
            }
            return reinterpret_cast<LRESULT>(st->bgBrush);
        }
        case WM_CTLCOLORLISTBOX:
        case WM_CTLCOLOREDIT: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            SetBkColor(hdc, RGB(34, 38, 46));
            SetTextColor(hdc, RGB(240, 244, 248));
            return reinterpret_cast<LRESULT>(st->editBrush);
        }
        case WM_ERASEBKGND: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            RECT rc{};
            GetClientRect(hwnd, &rc);
            FillRect(hdc, &rc, st->bgBrush);
            return 1;
        }
        case WM_COMMAND: {
            int id = LOWORD(wParam);
            int code = HIWORD(wParam);
            if (id == IDC_DISCOVERY_LIST && (code == LBN_SELCHANGE || code == LBN_DBLCLK)) {
                LRESULT sel = SendMessageW(st->discoveryList, LB_GETCURSEL, 0, 0);
                if (sel != LB_ERR && static_cast<size_t>(sel) < st->discovered.size()) {
                    SetWindowTextW(st->hostEdit, utf8ToWide(st->discovered[sel].hostPort()).c_str());
                    SetFocus(st->pinEdit);
                }
                return 0;
            }
            if (id == IDC_CONNECT_BTN || id == IDOK) {
                wchar_t hbuf[256]{}, pbuf[32]{};
                GetWindowTextW(st->hostEdit, hbuf, 256);
                GetWindowTextW(st->pinEdit, pbuf, 32);
                std::string hostStr = wideToUtf8(hbuf);
                std::string pinStr = wideToUtf8(pbuf);
                std::string parsedHost;
                int parsedPort = 8081;
                if (!proto::parseHostPort(hostStr, parsedHost, parsedPort)) {
                    SetWindowTextW(st->statusLbl, L"Enter a valid Host IP:Port");
                    return 0;
                }
                if (pinStr.size() != 6) {
                    SetWindowTextW(st->statusLbl, L"Please enter the 6-digit PIN from the Mac menu bar.");
                    SetFocus(st->pinEdit);
                    return 0;
                }
                st->params->hostPort = parsedHost + ":" + std::to_string(parsedPort);
                st->params->pin = pinStr;
                st->params->accepted = true;
                saveHost(st->params->hostPort);
                st->done = true;
                DestroyWindow(hwnd);
                return 0;
            }
            if (id == IDCANCEL) {
                st->params->accepted = false;
                st->done = true;
                DestroyWindow(hwnd);
                return 0;
            }
            break;
        }
        case WM_CLOSE:
            if (st) {
                st->params->accepted = false;
                st->done = true;
            }
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            if (st) {
                st->mdns.stop();
                if (st->titleFont) DeleteObject(st->titleFont);
                if (st->bodyFont) DeleteObject(st->bodyFont);
                if (st->bgBrush) DeleteObject(st->bgBrush);
                if (st->editBrush) DeleteObject(st->editBrush);
            }
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool showConnectDialog(HINSTANCE hInst, ConnectParams& params) {
    static bool registered = false;
    const wchar_t* kCls = L"MacScreenViewerConnectDlg";
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = ConnectDlgProc;
        wc.hInstance = hInst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kCls;
        wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        RegisterClassExW(&wc);
        registered = true;
    }

    ConnectDlgState st;
    st.params = &params;

    RECT wr{0, 0, 400, 388};
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&wr, style, FALSE);
    int w = wr.right - wr.left;
    int h = wr.bottom - wr.top;
    int sx = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
    int sy = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;

    HWND dlg = CreateWindowExW(0, kCls, L"Mac Screen Viewer — Connect", style,
                               sx, sy, w, h, nullptr, nullptr, hInst, &st);
    if (!dlg) return false;

    ShowWindow(dlg, SW_SHOW);
    UpdateWindow(dlg);

    MSG msg{};
    while (!st.done && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    return params.accepted;
}

// --- Input Sender with Mouse-Move & Wheel Coalescing ---

class InputSender {
public:
    void start(SOCKET sock) {
        stop();
        sock_ = sock;
        running_.store(true);
        thread_ = std::thread([this] { run(); });
    }

    void stop() {
        if (running_.exchange(false)) {
            cv_.notify_all();
            if (thread_.joinable()) thread_.join();
        }
        sock_ = INVALID_SOCKET;
        std::lock_guard<std::mutex> lk(mu_);
        queue_.clear();
        rawQueue_.clear();
        hasPendingMove_ = false;
        pendingWheelX_ = 0;
        pendingWheelY_ = 0;
    }

    void queueMouseMove(double x, double y) {
        std::lock_guard<std::mutex> lk(mu_);
        hasPendingMove_ = true;
        moveX_ = x;
        moveY_ = y;
        cv_.notify_one();
    }

    void queueWheel(int dx, int dy) {
        std::lock_guard<std::mutex> lk(mu_);
        pendingWheelX_ += dx;
        pendingWheelY_ += dy;
        cv_.notify_one();
    }

    void queueOrderedJson(std::string json) {
        std::lock_guard<std::mutex> lk(mu_);
        flushCoalescedLocked();
        queue_.push_back(std::move(json));
        cv_.notify_one();
    }

    void sendMouseButton(const char* type, int button, double x, double y) {
        char buf[128];
        snprintf(buf, sizeof(buf), "{\"t\":\"%s\",\"b\":%d,\"x\":%.5f,\"y\":%.5f}", type, button, x, y);
        queueOrderedJson(buf);
    }

    void sendKey(const char* type, const char* code, const keymap::Modifiers& m) {
        char buf[220];
        snprintf(buf, sizeof(buf),
                 "{\"t\":\"%s\",\"code\":\"%s\",\"mods\":{\"ctrl\":%s,\"shift\":%s,\"alt\":%s,\"meta\":%s}}",
                 type, code,
                 m.ctrl ? "true" : "false",
                 m.shift ? "true" : "false",
                 m.alt ? "true" : "false",
                 m.meta ? "true" : "false");
        queueOrderedJson(buf);
    }

    void sendControl(const char* action) {
        char buf[96];
        snprintf(buf, sizeof(buf), "{\"t\":\"ctrl\",\"action\":\"%s\"}", action);
        queueOrderedJson(buf);
    }

    void sendPingNow() {
        std::lock_guard<std::mutex> lk(mu_);
        sendPing_ = true;
        cv_.notify_one();
    }

    void queueRawPacket(uint8_t msgType, std::string payload) {
        std::lock_guard<std::mutex> lk(mu_);
        if (rawQueue_.size() >= 8) rawQueue_.pop_front();
        rawQueue_.push_back({msgType, std::move(payload)});
        cv_.notify_one();
    }

private:
    struct RawPacket {
        uint8_t type = 0;
        std::string payload;
    };
    void flushCoalescedLocked() {
        if (hasPendingMove_) {
            char buf[96];
            snprintf(buf, sizeof(buf), "{\"t\":\"mm\",\"x\":%.5f,\"y\":%.5f}", moveX_, moveY_);
            queue_.emplace_back(buf);
            hasPendingMove_ = false;
        }
        if (pendingWheelX_ != 0 || pendingWheelY_ != 0) {
            char buf[96];
            snprintf(buf, sizeof(buf), "{\"t\":\"wh\",\"dx\":%d,\"dy\":%d}", pendingWheelX_, pendingWheelY_);
            queue_.emplace_back(buf);
            pendingWheelX_ = 0;
            pendingWheelY_ = 0;
        }
    }

    void run() {
        constexpr uint64_t kMinMoveIntervalUs = 4167; // 240 Hz cap for standalone mm bursts
        uint64_t lastMoveSendUs = 0;
        while (running_.load()) {
            std::deque<std::string> batch;
            std::deque<RawPacket> rawBatch;
            bool doPing = false;
            int waitMs = 0;
            {
                std::unique_lock<std::mutex> lk(mu_);
                cv_.wait(lk, [this] {
                    return !running_.load() || !queue_.empty() || !rawQueue_.empty() || hasPendingMove_ ||
                           pendingWheelX_ != 0 || pendingWheelY_ != 0 || sendPing_;
                });
                if (!running_.load()) break;

                uint64_t nowUs = proto::nowMonotonicUs();
                // Always flush immediately if ordered events (clicks/keys) are waiting;
                // pace standalone mouse moves to <= 240 Hz to avoid saturating TCP during fast drags.
                bool hasOrdered = !queue_.empty();
                bool moveDue = hasPendingMove_ && (nowUs - lastMoveSendUs >= kMinMoveIntervalUs);
                if (hasOrdered || pendingWheelX_ != 0 || pendingWheelY_ != 0) {
                    if (hasPendingMove_) lastMoveSendUs = nowUs;
                    flushCoalescedLocked();
                } else if (moveDue) {
                    lastMoveSendUs = nowUs;
                    flushCoalescedLocked();
                } else if (hasPendingMove_) {
                    uint64_t remUs = kMinMoveIntervalUs - (nowUs - lastMoveSendUs);
                    waitMs = static_cast<int>(std::max<uint64_t>(1, (remUs + 999) / 1000));
                }

                batch.swap(queue_);
                rawBatch.swap(rawQueue_);
                doPing = sendPing_;
                sendPing_ = false;
            }

            SOCKET s = sock_;
            if (s == INVALID_SOCKET) break;

            for (const auto& msg : batch) {
                if (!proto::sendJsonPacket(s, proto::MSG_INPUT_JSON, msg)) {
                    running_.store(false);
                    return;
                }
            }
            for (const auto& rp : rawBatch) {
                if (!proto::sendPacket(s, rp.type, rp.payload.data(),
                                       static_cast<uint32_t>(rp.payload.size()))) {
                    running_.store(false);
                    return;
                }
            }
            if (doPing) {
                if (!proto::sendPacket(s, proto::MSG_PING, nullptr, 0, proto::nowMonotonicUs())) {
                    running_.store(false);
                    return;
                }
            }
            if (batch.empty() && rawBatch.empty() && !doPing && waitMs > 0) {
                std::unique_lock<std::mutex> lk(mu_);
                cv_.wait_for(lk, std::chrono::milliseconds(waitMs), [this] {
                    return !running_.load() || !queue_.empty() || !rawQueue_.empty() ||
                           pendingWheelX_ != 0 || pendingWheelY_ != 0 || sendPing_;
                });
            }
        }
    }

    SOCKET sock_ = INVALID_SOCKET;
    std::atomic<bool> running_{false};
    std::thread thread_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<std::string> queue_;
    std::deque<RawPacket> rawQueue_;
    bool hasPendingMove_ = false;
    double moveX_ = 0.5;
    double moveY_ = 0.5;
    int pendingWheelX_ = 0;
    int pendingWheelY_ = 0;
    bool sendPing_ = false;
};

// --- Encoded Video Packet ---

struct EncodedPacket {
    bool isKeyframe = false;
    uint64_t ptsUs = 0;
    std::vector<uint8_t> data;
};

// --- Global App Context ---

struct AppState {
    HINSTANCE hInst = nullptr;
    HWND hwnd = nullptr;
    std::string host;
    int port = 8081;
    std::string pin;

    // Window state
    bool isFullscreen = false;
    WINDOWPLACEMENT savedPlacement{};
    DWORD savedStyle = 0;
    DWORD savedExStyle = 0;

    // Low-level keyboard grab (RightCtrl + F11)
    bool keyboardGrab = false;
    HHOOK kbHook = nullptr;

    // UI toggles
    std::atomic<bool> showStats{true};
    std::atomic<bool> wantReconnect{false};
    std::atomic<bool> stopAll{false};
    std::atomic<bool> localCursor{false};
    std::atomic<bool> clipboardSync{false};
    std::atomic<bool> audioEnabled{false};

    // Phase 4: Clipboard sync & WASAPI audio playback
    std::mutex clipMu;
    std::string lastRemoteClipUtf8;
    std::string pendingSetClipUtf8;
    uint64_t ignoreClipUntilUs = 0;
    MacAudioPlayer audio;

    // Renderer (owned by render thread)
    D3D11Renderer renderer;
    std::mutex videoRectMu;
    VideoRect currentVideoRect{0, 0, 1920, 1080};
    std::atomic<int> videoW{1920};
    std::atomic<int> videoH{1080};

    // Resize request
    std::atomic<bool> pendingResize{false};
    std::atomic<UINT> resizeW{1280};
    std::atomic<UINT> resizeH{720};

    // Network & Input
    std::mutex sockMu;
    SOCKET activeSock = INVALID_SOCKET;
    InputSender input;
    std::atomic<uint64_t> lastKfReqUs{0};

    // Video packet queue (net -> decode)
    std::mutex pktMu;
    std::condition_variable pktCv;
    std::deque<EncodedPacket> pktQueue;
    bool needDecoderReset = false;
    proto::StreamConfig streamCfg;
    bool cfgUpdated = false;

    // Latest decoded frame slot (decode -> render)
    std::mutex frameMu;
    std::condition_variable frameCv;
    bool hasNewFrame = false;
    DecodedFrameInfo latestFrame;

    // Overlay / banner status
    std::mutex statusMu;
    std::wstring bannerText;
    std::wstring toastText;
    uint64_t toastExpireUs = 0;
    bool overlayDirty = true;

    // Live stats
    std::mutex statsMu;
    std::string decoderName = "Initializing...";
    std::string gpuName;
    std::string codecLabel = "HEVC";
    std::atomic<uint64_t> bytesThisWindow{0};
    std::atomic<uint64_t> framesReceived{0};
    std::atomic<uint64_t> framesRendered{0};
    std::atomic<uint64_t> droppedPackets{0};
    std::atomic<uint64_t> lastRxPktUs{0};
    std::atomic<uint64_t> maxGapUsThisWindow{0};
    std::atomic<int> queueDepthNow{0};
    std::atomic<double> rttMs{0.0};
    std::atomic<double> decodeMs{0.0};
    std::atomic<int> rxFps{0};
    std::atomic<int> displayFps{0};
    std::atomic<int> maxGapMs{0};
    std::atomic<double> bitrateMbps{0.0};
    std::atomic<bool> decoderIsHw{false};
    std::atomic<bool> connected{false};

    // Auth failure message for returning to dialog
    std::mutex authErrMu;
    std::string authErrMsg;
    std::atomic<bool> returnToDialog{false};

    // Threads
    std::thread netThread;
    std::thread decodeThread;
    std::thread renderThread;
    std::thread pingThread;
};

AppState* g_app = nullptr;

// Helper to map client pixel coordinates to normalized [0..1] video content coords
bool mapClientToVideo(int px, int py, double& nx, double& ny) {
    if (!g_app) return false;
    VideoRect vr;
    {
        std::lock_guard<std::mutex> lk(g_app->videoRectMu);
        vr = g_app->currentVideoRect;
    }
    if (vr.w <= 1.0f || vr.h <= 1.0f) return false;
    nx = (static_cast<double>(px) - static_cast<double>(vr.x)) / static_cast<double>(vr.w);
    ny = (static_cast<double>(py) - static_cast<double>(vr.y)) / static_cast<double>(vr.h);
    nx = std::max(0.0, std::min(1.0, nx));
    ny = std::max(0.0, std::min(1.0, ny));
    return true;
}

void showToast(const std::wstring& msg, int durationMs = 2200) {
    if (!g_app) return;
    std::lock_guard<std::mutex> lk(g_app->statusMu);
    g_app->toastText = msg;
    g_app->toastExpireUs = proto::nowMonotonicUs() + static_cast<uint64_t>(durationMs) * 1000ULL;
    g_app->overlayDirty = true;
    g_app->frameCv.notify_one();
}

void setBanner(const std::wstring& msg) {
    if (!g_app) return;
    std::lock_guard<std::mutex> lk(g_app->statusMu);
    g_app->bannerText = msg;
    g_app->overlayDirty = true;
    g_app->frameCv.notify_one();
}

void toggleFullscreen(HWND hwnd) {
    if (!g_app) return;
    DWORD style = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE));
    if (!g_app->isFullscreen) {
        g_app->savedStyle = style;
        g_app->savedExStyle = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_EXSTYLE));
        g_app->savedPlacement.length = sizeof(WINDOWPLACEMENT);
        GetWindowPlacement(hwnd, &g_app->savedPlacement);

        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi)) {
            SetWindowLongPtrW(hwnd, GWL_STYLE, style & ~(WS_OVERLAPPEDWINDOW));
            SetWindowPos(hwnd, HWND_TOP,
                         mi.rcMonitor.left, mi.rcMonitor.top,
                         mi.rcMonitor.right - mi.rcMonitor.left,
                         mi.rcMonitor.bottom - mi.rcMonitor.top,
                         SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
            g_app->isFullscreen = true;
        }
    } else {
        SetWindowLongPtrW(hwnd, GWL_STYLE, g_app->savedStyle);
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, g_app->savedExStyle);
        SetWindowPlacement(hwnd, &g_app->savedPlacement);
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        g_app->isFullscreen = false;
    }
}

void setKeyboardGrab(bool enable);

LRESULT CALLBACK LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION && g_app && g_app->keyboardGrab && GetForegroundWindow() == g_app->hwnd) {
        auto* k = reinterpret_cast<KBDLLHOOKSTRUCT*>(lParam);
        bool isDown = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
        bool isUp   = (wParam == WM_KEYUP   || wParam == WM_SYSKEYUP);
        bool isExt  = (k->flags & LLKHF_EXTENDED) != 0;

        // Release hotkey: RightCtrl + F11
        if (isDown && k->vkCode == VK_F11 && (GetAsyncKeyState(VK_RCONTROL) & 0x8000)) {
            setKeyboardGrab(false);
            showToast(L"Keyboard Grab: OFF");
            return 1;
        }
        // Always let F11 toggle fullscreen
        if (isDown && k->vkCode == VK_F11 && !(GetAsyncKeyState(VK_RCONTROL) & 0x8000)) {
            PostMessageW(g_app->hwnd, WM_KEYDOWN, VK_F11, 0);
            return 1;
        }
        // Always let Ctrl+Shift+S toggle stats
        if (isDown && k->vkCode == 'S' &&
            (GetAsyncKeyState(VK_CONTROL) & 0x8000) &&
            (GetAsyncKeyState(VK_SHIFT) & 0x8000)) {
            bool cur = g_app->showStats.load();
            g_app->showStats.store(!cur);
            g_app->overlayDirty = true;
            g_app->frameCv.notify_one();
            return 1;
        }

        if (isDown || isUp) {
            const char* code = keymap::vkToDomCode(k->vkCode, k->scanCode, isExt);
            if (code) {
                keymap::Modifiers m = keymap::queryCurrentModifiers();
                g_app->input.sendKey(isDown ? "kd" : "ku", code, m);
            }
            return 1; // Swallow so Windows doesn't trigger Alt+Tab / Start Menu!
        }
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

void setKeyboardGrab(bool enable) {
    if (!g_app) return;
    if (enable && !g_app->kbHook) {
        g_app->kbHook = SetWindowsHookExW(WH_KEYBOARD_LL, LowLevelKeyboardProc, GetModuleHandleW(nullptr), 0);
        g_app->keyboardGrab = (g_app->kbHook != nullptr);
    } else if (!enable && g_app->kbHook) {
        UnhookWindowsHookEx(g_app->kbHook);
        g_app->kbHook = nullptr;
        g_app->keyboardGrab = false;
    }
}

void applyAudioConfig(AppState* app, const proto::StreamConfig& cfg) {
    bool enable = cfg.audio && (cfg.audioFormat.empty() || cfg.audioFormat == "s16le");
    app->audioEnabled.store(enable);
    if (enable) {
        app->audio.start(cfg.audioSampleRate > 0 ? cfg.audioSampleRate : 48000,
                         cfg.audioChannels > 0 ? cfg.audioChannels : 2);
    } else {
        app->audio.stop();
    }
}

bool setWindowsClipboardUtf8(HWND hwnd, const std::string& utf8) {
    std::wstring wide = utf8ToWide(utf8);
    size_t bytes = (wide.size() + 1) * sizeof(wchar_t);
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!hMem) return false;
    void* dst = GlobalLock(hMem);
    if (!dst) {
        GlobalFree(hMem);
        return false;
    }
    memcpy(dst, wide.c_str(), bytes);
    GlobalUnlock(hMem);

    bool opened = false;
    for (int i = 0; i < 4; ++i) {
        if (OpenClipboard(hwnd)) { opened = true; break; }
        Sleep(5);
    }
    if (!opened) {
        GlobalFree(hMem);
        return false;
    }
    EmptyClipboard();
    if (!SetClipboardData(CF_UNICODETEXT, hMem)) {
        GlobalFree(hMem);
        CloseClipboard();
        return false;
    }
    CloseClipboard();
    return true;
}

bool readWindowsClipboardUtf8(HWND hwnd, std::string& outUtf8) {
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) return false;
    if (!OpenClipboard(hwnd)) return false;
    bool ok = false;
    HANDLE hData = GetClipboardData(CF_UNICODETEXT);
    if (hData) {
        const wchar_t* wstr = static_cast<const wchar_t*>(GlobalLock(hData));
        if (wstr) {
            outUtf8 = wideToUtf8(wstr);
            GlobalUnlock(hData);
            ok = true;
        }
    }
    CloseClipboard();
    return ok;
}

void requestKeyframeThrottled() {
    if (!g_app) return;
    uint64_t now = proto::nowMonotonicUs();
    uint64_t prev = g_app->lastKfReqUs.load();
    if (now - prev > 1000000ULL) {
        g_app->lastKfReqUs.store(now);
        g_app->input.sendControl("request_keyframe");
    }
}

// --- Network Reader Thread (with auto-reconnect) ---

void networkThreadFunc(AppState* app) {
    while (!app->stopAll.load()) {
        std::string connErr;
        setBanner(L"Connecting to " + utf8ToWide(app->host) + L":" + std::to_wstring(app->port) + L"...");
        SOCKET sock = proto::connectTcpLowLatency(app->host, app->port, 4000, app->stopAll, connErr);
        if (sock == INVALID_SOCKET) {
            if (app->stopAll.load()) break;
            setBanner(utf8ToWide(connErr) + L" — retrying...");
            for (int i = 0; i < 15 && !app->stopAll.load(); ++i) Sleep(100);
            continue;
        }

        // Authenticate with 6-digit PIN
        std::string authJson = "{\"pin\":\"" + proto::jsonEscape(app->pin) + "\"}";
        if (!proto::sendJsonPacket(sock, proto::MSG_AUTH_REQ, authJson)) {
            closesocket(sock);
            setBanner(L"Failed to send auth request — retrying...");
            Sleep(1000);
            continue;
        }

        uint8_t hdrBuf[proto::HEADER_SIZE];
        if (!proto::recvExact(sock, hdrBuf, proto::HEADER_SIZE, app->stopAll)) {
            closesocket(sock);
            if (app->stopAll.load()) break;
            setBanner(L"Connection closed during auth — retrying...");
            Sleep(1000);
            continue;
        }

        proto::Header hdr = proto::decodeHeader(hdrBuf);
        if (hdr.payloadLen > proto::MAX_PAYLOAD_SIZE) {
            closesocket(sock);
            Sleep(1000);
            continue;
        }

        std::vector<uint8_t> payload(hdr.payloadLen);
        if (hdr.payloadLen > 0 && !proto::recvExact(sock, payload.data(), hdr.payloadLen, app->stopAll)) {
            closesocket(sock);
            Sleep(1000);
            continue;
        }

        std::string payloadStr(payload.begin(), payload.end());
        if (hdr.type == proto::MSG_AUTH_ERR) {
            std::string errMsg = "Invalid PIN";
            proto::jsonGetString(payloadStr, "error", errMsg);
            closesocket(sock);
            {
                std::lock_guard<std::mutex> lk(app->authErrMu);
                app->authErrMsg = errMsg;
            }
            app->returnToDialog.store(true);
            PostMessageW(app->hwnd, WM_APP_AUTH_FAILED, 0, 0);
            return;
        }

        if (hdr.type != proto::MSG_AUTH_OK) {
            closesocket(sock);
            setBanner(L"Unexpected handshake response — retrying...");
            Sleep(1000);
            continue;
        }

        // Parse initial stream config
        proto::StreamConfig cfg = proto::parseStreamConfig(payloadStr);
        app->localCursor.store(cfg.localCursor);
        app->clipboardSync.store(cfg.clipboardSync);
        applyAudioConfig(app, cfg);
        saveHost(app->host + ":" + std::to_string(app->port));
        app->videoW.store(cfg.width);
        app->videoH.store(cfg.height);
        {
            std::lock_guard<std::mutex> lk(app->statsMu);
            app->codecLabel = (cfg.codec == "h264" || cfg.codec == "avc") ? "H.264" : "HEVC";
        }
        {
            std::lock_guard<std::mutex> lk(app->pktMu);
            app->pktQueue.clear();
            app->streamCfg = cfg;
            app->cfgUpdated = true;
            app->needDecoderReset = true;
            app->pktCv.notify_one();
        }

        {
            std::lock_guard<std::mutex> lk(app->sockMu);
            app->activeSock = sock;
        }
        app->input.start(sock);
        app->lastRxPktUs.store(0, std::memory_order_relaxed);
        app->maxGapUsThisWindow.store(0, std::memory_order_relaxed);
        app->queueDepthNow.store(0, std::memory_order_relaxed);
        app->connected.store(true);
        setBanner(L""); // Clear banner on live connection!

        // Main receive loop
        bool waitingForKf = true;
        while (!app->stopAll.load()) {
            if (!proto::recvExact(sock, hdrBuf, proto::HEADER_SIZE, app->stopAll)) {
                break;
            }
            hdr = proto::decodeHeader(hdrBuf);
            if (hdr.payloadLen > proto::MAX_PAYLOAD_SIZE) {
                break;
            }

            app->bytesThisWindow.fetch_add(proto::HEADER_SIZE + hdr.payloadLen, std::memory_order_relaxed);

            if (hdr.type == proto::MSG_VIDEO_KEYFRAME || hdr.type == proto::MSG_VIDEO_FRAME) {
                bool isKf = (hdr.type == proto::MSG_VIDEO_KEYFRAME);
                EncodedPacket pkt;
                pkt.isKeyframe = isKf;
                pkt.ptsUs = hdr.timestampUs;
                pkt.data.resize(hdr.payloadLen);
                if (hdr.payloadLen > 0 && !proto::recvExact(sock, pkt.data.data(), hdr.payloadLen, app->stopAll)) {
                    break;
                }

                // Track packet arrival rate & worst inter-frame gap (catches Wi-Fi/TCP stalls immediately)
                uint64_t rxNowUs = proto::nowMonotonicUs();
                uint64_t prevRxUs = app->lastRxPktUs.exchange(rxNowUs, std::memory_order_relaxed);
                app->framesReceived.fetch_add(1, std::memory_order_relaxed);
                if (prevRxUs > 0 && rxNowUs > prevRxUs) {
                    uint64_t gap = rxNowUs - prevRxUs;
                    uint64_t curMax = app->maxGapUsThisWindow.load(std::memory_order_relaxed);
                    while (gap > curMax &&
                           !app->maxGapUsThisWindow.compare_exchange_weak(curMax, gap, std::memory_order_relaxed)) {}
                }

                if (waitingForKf && !isKf) {
                    app->droppedPackets.fetch_add(1, std::memory_order_relaxed);
                    requestKeyframeThrottled();
                    continue;
                }
                if (isKf) waitingForKf = false;

                std::lock_guard<std::mutex> lk(app->pktMu);
                // If decoder falls severely behind (> 60 frames), flush and request fresh keyframe
                if (app->pktQueue.size() > 60 && !isKf) {
                    app->droppedPackets.fetch_add(app->pktQueue.size(), std::memory_order_relaxed);
                    app->pktQueue.clear();
                    app->queueDepthNow.store(0, std::memory_order_relaxed);
                    waitingForKf = true;
                    requestKeyframeThrottled();
                    continue;
                }
                if (isKf && app->pktQueue.size() > 4) {
                    // Jump straight to newest IDR keyframe for minimum latency!
                    app->droppedPackets.fetch_add(app->pktQueue.size(), std::memory_order_relaxed);
                    app->pktQueue.clear();
                }
                app->pktQueue.push_back(std::move(pkt));
                app->queueDepthNow.store(static_cast<int>(app->pktQueue.size()), std::memory_order_relaxed);
                app->pktCv.notify_one();
            } else if (hdr.type == proto::MSG_CONFIG_UPDATE) {
                std::vector<uint8_t> buf(hdr.payloadLen);
                if (hdr.payloadLen > 0 && !proto::recvExact(sock, buf.data(), hdr.payloadLen, app->stopAll)) {
                    break;
                }
                std::string json(buf.begin(), buf.end());
                proto::StreamConfig newCfg = proto::parseStreamConfig(json, cfg);
                if (newCfg.codec.empty()) newCfg.codec = cfg.codec;
                if (newCfg.width <= 0) newCfg.width = cfg.width;
                if (newCfg.height <= 0) newCfg.height = cfg.height;

                bool reinit = (newCfg.codec != cfg.codec || newCfg.width != cfg.width || newCfg.height != cfg.height);
                bool cursorChanged = (newCfg.localCursor != cfg.localCursor);
                cfg = newCfg;
                app->localCursor.store(cfg.localCursor);
                app->clipboardSync.store(cfg.clipboardSync);
                applyAudioConfig(app, cfg);
                if (cursorChanged) {
                    PostMessageW(app->hwnd, WM_APP_CURSOR_REFRESH, 0, 0);
                }
                if (reinit) {
                    app->videoW.store(cfg.width);
                    app->videoH.store(cfg.height);
                    {
                        std::lock_guard<std::mutex> lk(app->statsMu);
                        app->codecLabel = (cfg.codec == "h264" || cfg.codec == "avc") ? "H.264" : "HEVC";
                    }
                    waitingForKf = true;
                    std::lock_guard<std::mutex> lk(app->pktMu);
                    app->pktQueue.clear();
                    app->streamCfg = cfg;
                    app->cfgUpdated = true;
                    app->needDecoderReset = true;
                    app->pktCv.notify_one();
                    requestKeyframeThrottled();
                }
            } else if (hdr.type == proto::MSG_CLIPBOARD_TEXT) {
                std::vector<uint8_t> buf(hdr.payloadLen);
                if (hdr.payloadLen > 0 && !proto::recvExact(sock, buf.data(), hdr.payloadLen, app->stopAll)) {
                    break;
                }
                if (app->clipboardSync.load() && hdr.payloadLen <= proto::MAX_CLIPBOARD_BYTES) {
                    std::string text(buf.begin(), buf.end());
                    {
                        std::lock_guard<std::mutex> clk(app->clipMu);
                        app->pendingSetClipUtf8 = std::move(text);
                    }
                    PostMessageW(app->hwnd, WM_APP_SET_CLIPBOARD, 0, 0);
                }
            } else if (hdr.type == proto::MSG_AUDIO_PCM) {
                std::vector<uint8_t> buf(hdr.payloadLen);
                if (hdr.payloadLen > 0 && !proto::recvExact(sock, buf.data(), hdr.payloadLen, app->stopAll)) {
                    break;
                }
                if (app->audioEnabled.load() && hdr.payloadLen > 0) {
                    app->audio.pushPcm(buf.data(), buf.size());
                }
            } else if (hdr.type == proto::MSG_PONG) {
                if (hdr.payloadLen > 0) {
                    std::vector<uint8_t> skip(hdr.payloadLen);
                    if (!proto::recvExact(sock, skip.data(), hdr.payloadLen, app->stopAll)) break;
                }
                uint64_t now = proto::nowMonotonicUs();
                if (now >= hdr.timestampUs) {
                    double rtt = static_cast<double>(now - hdr.timestampUs) / 1000.0;
                    app->rttMs.store(rtt);
                }
            } else {
                // Unknown message — discard payload cleanly
                if (hdr.payloadLen > 0) {
                    std::vector<uint8_t> skip(hdr.payloadLen);
                    if (!proto::recvExact(sock, skip.data(), hdr.payloadLen, app->stopAll)) break;
                }
            }
        }

        // Disconnected
        app->connected.store(false);
        app->audioEnabled.store(false);
        app->audio.stop();
        app->input.sendControl("release_all");
        app->input.stop();
        {
            std::lock_guard<std::mutex> lk(app->sockMu);
            app->activeSock = INVALID_SOCKET;
        }
        closesocket(sock);

        if (!app->stopAll.load()) {
            setBanner(L"Disconnected from Mac — reconnecting...");
            for (int i = 0; i < 12 && !app->stopAll.load(); ++i) Sleep(100);
        }
    }
}

// --- Hardware Decode Thread ---

void decodeThreadFunc(AppState* app) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    MfVideoDecoder decoder;
    bool initialized = false;
    bool waitingForKeyframe = true;

    while (!app->stopAll.load()) {
        EncodedPacket pkt;
        proto::StreamConfig cfg;
        bool doInit = false;
        {
            std::unique_lock<std::mutex> lk(app->pktMu);
            app->pktCv.wait(lk, [&] {
                return app->stopAll.load() || app->needDecoderReset || !app->pktQueue.empty();
            });
            if (app->stopAll.load()) break;
            if (app->needDecoderReset) {
                cfg = app->streamCfg;
                app->needDecoderReset = false;
                app->cfgUpdated = false;
                doInit = true;
            } else {
                pkt = std::move(app->pktQueue.front());
                app->pktQueue.pop_front();
                app->queueDepthNow.store(static_cast<int>(app->pktQueue.size()), std::memory_order_relaxed);
            }
        }

        if (doInit) {
            std::string decInfo, decErr;
            if (decoder.init(app->renderer.device(), app->renderer.context(),
                             cfg.codec, cfg.width, cfg.height, decInfo, decErr)) {
                initialized = true;
                waitingForKeyframe = true;
                app->decoderIsHw.store(decoder.isHardware());
                std::lock_guard<std::mutex> lk(app->statsMu);
                app->decoderName = decInfo;
            } else {
                initialized = false;
                app->decoderIsHw.store(false);
                std::lock_guard<std::mutex> lk(app->statsMu);
                app->decoderName = "ERR: " + decErr;
                setBanner(utf8ToWide(decErr));
            }
            continue;
        }

        if (!initialized) {
            continue;
        }
        if (waitingForKeyframe && !pkt.isKeyframe) {
            continue;
        }
        if (pkt.isKeyframe) {
            waitingForKeyframe = false;
        }

        bool hasFrame = false;
        DecodedFrameInfo frame;
        std::string decErr;
        if (!decoder.decodeAccessUnit(pkt.data.data(), pkt.data.size(), pkt.ptsUs, pkt.isKeyframe,
                                      hasFrame, frame, decErr)) {
            waitingForKeyframe = true;
            requestKeyframeThrottled();
            continue;
        }

        if (hasFrame) {
            // Exponential smoothing for decode ms readout
            double prev = app->decodeMs.load();
            double cur = frame.decodeMs > 0.0 ? frame.decodeMs : prev;
            app->decodeMs.store(prev > 0.01 ? (prev * 0.8 + cur * 0.2) : cur);
            app->videoW.store(frame.displayWidth);
            app->videoH.store(frame.displayHeight);

            std::lock_guard<std::mutex> lk(app->frameMu);
            app->latestFrame = std::move(frame);
            app->hasNewFrame = true;
            app->frameCv.notify_one();
        }
    }

    decoder.shutdown();
    CoUninitialize();
}

// --- Render Thread (FLIP_DISCARD, single latest frame) ---

void renderThreadFunc(AppState* app) {
    uint64_t lastStatsTickUs = proto::nowMonotonicUs();
    uint64_t lastFramesCount = 0;
    uint64_t lastRxCount = 0;

    while (!app->stopAll.load()) {
        DecodedFrameInfo frameToDraw;
        bool gotFrame = false;
        bool forcePresent = false;

        {
            std::unique_lock<std::mutex> lk(app->frameMu);
            app->frameCv.wait_for(lk, std::chrono::milliseconds(50), [&] {
                return app->stopAll.load() || app->hasNewFrame || app->pendingResize.load() || app->overlayDirty;
            });
            if (app->stopAll.load()) break;
            if (app->hasNewFrame) {
                frameToDraw = std::move(app->latestFrame);
                app->hasNewFrame = false;
                gotFrame = true;
            }
        }

        if (app->pendingResize.exchange(false)) {
            app->renderer.resize(app->resizeW.load(), app->resizeH.load());
            forcePresent = true;
        }

        if (gotFrame) {
            app->renderer.uploadFrame(frameToDraw);
            app->framesRendered.fetch_add(1, std::memory_order_relaxed);
            VideoRect vr = app->renderer.computeContentRect(
                app->renderer.lastVideoW(), app->renderer.lastVideoH());
            std::lock_guard<std::mutex> lk(app->videoRectMu);
            app->currentVideoRect = vr;
        }

        // Update stats & overlay every 500ms (halves overlay overhead) or immediately when dirty
        uint64_t nowUs = proto::nowMonotonicUs();
        bool statsTick = (nowUs - lastStatsTickUs) >= 500000ULL;
        if (statsTick) {
            double dtSec = static_cast<double>(nowUs - lastStatsTickUs) / 1000000.0;
            uint64_t f = app->framesRendered.load();
            uint64_t rx = app->framesReceived.load();
            uint64_t b = app->bytesThisWindow.exchange(0);
            uint64_t maxGap = app->maxGapUsThisWindow.exchange(0);
            int fps = static_cast<int>(std::llround(static_cast<double>(f - lastFramesCount) / dtSec));
            int rxf = static_cast<int>(std::llround(static_cast<double>(rx - lastRxCount) / dtSec));
            double mbps = (static_cast<double>(b) * 8.0) / (dtSec * 1000000.0);
            app->displayFps.store(fps);
            app->rxFps.store(rxf);
            app->maxGapMs.store(static_cast<int>(maxGap / 1000ULL));
            app->bitrateMbps.store(mbps);
            lastFramesCount = f;
            lastRxCount = rx;
            lastStatsTickUs = nowUs;
        }

        bool dirty = false;
        std::wstring banner, toast;
        bool toastActive = false;
        {
            std::lock_guard<std::mutex> lk(app->statusMu);
            banner = app->bannerText;
            if (!app->toastText.empty() && nowUs < app->toastExpireUs) {
                toast = app->toastText;
                toastActive = true;
            } else if (!app->toastText.empty()) {
                app->toastText.clear();
                app->overlayDirty = true;
            }
            dirty = app->overlayDirty;
            app->overlayDirty = false;
        }

        if (statsTick || dirty) {
            if (!banner.empty()) {
                app->renderer.setOverlayText(banner, L"", true);
                forcePresent = true;
            } else if (toastActive) {
                app->renderer.setOverlayText(toast, L"", false);
                forcePresent = true;
            } else if (app->showStats.load()) {
                std::string codec, dec;
                {
                    std::lock_guard<std::mutex> lk(app->statsMu);
                    codec = app->codecLabel;
                    dec = app->decoderName;
                }
                wchar_t line1[256];
                swprintf(line1, 256,
                         L"%ls · %dx%d · rx %d / ren %d fps · %.1f Mbps · gap %d ms · q %d · drop %llu · RTT %.1f ms · Dec %.2f ms",
                         utf8ToWide(codec).c_str(),
                         app->videoW.load(), app->videoH.load(),
                         app->rxFps.load(),
                         app->displayFps.load(),
                         app->bitrateMbps.load(),
                         app->maxGapMs.load(),
                         app->queueDepthNow.load(),
                         static_cast<unsigned long long>(app->droppedPackets.load()),
                         app->rttMs.load(),
                         app->decodeMs.load());
                wchar_t line2[256];
                swprintf(line2, 256,
                         L"%ls · %ls · Clip:%ls · Audio:%ls · Grab:%ls [F11 | Ctrl+Shift+S | RightCtrl+F11]",
                         utf8ToWide(dec).c_str(),
                         utf8ToWide(app->gpuName).c_str(),
                         app->clipboardSync.load() ? L"ON" : L"OFF",
                         app->audioEnabled.load() ? L"ON" : L"OFF",
                         app->keyboardGrab ? L"ON" : L"OFF");
                app->renderer.setOverlayText(line1, line2, false);
                forcePresent = true;
            } else {
                app->renderer.setOverlayText(L"", L"", false);
                if (dirty) forcePresent = true;
            }
        }

        if (gotFrame || forcePresent) {
            app->renderer.renderAndPresent();
        }
    }
}

// --- Ping Thread (every 1 s) ---

void pingThreadFunc(AppState* app) {
    while (!app->stopAll.load()) {
        if (app->connected.load()) {
            app->input.sendPingNow();
        }
        for (int i = 0; i < 10 && !app->stopAll.load(); ++i) Sleep(100);
    }
}

// --- Main Viewer Window Procedure ---

LRESULT CALLBACK ViewerWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (!g_app) return DefWindowProcW(hwnd, msg, wParam, lParam);

    switch (msg) {
        case WM_SIZE: {
            if (wParam != SIZE_MINIMIZED) {
                UINT w = LOWORD(lParam);
                UINT h = HIWORD(lParam);
                if (w > 0 && h > 0) {
                    g_app->resizeW.store(w);
                    g_app->resizeH.store(h);
                    g_app->pendingResize.store(true);
                    g_app->frameCv.notify_one();
                }
            }
            return 0;
        }
        case WM_SETCURSOR: {
            if (LOWORD(lParam) == HTCLIENT && !g_app->localCursor.load() && g_app->connected.load()) {
                SetCursor(nullptr);
                return TRUE;
            }
            break;
        }
        case WM_MOUSEMOVE: {
            if (g_app->connected.load()) {
                double nx = 0.5, ny = 0.5;
                if (mapClientToVideo(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam), nx, ny)) {
                    g_app->input.queueMouseMove(nx, ny);
                }
            }
            return 0;
        }
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP:
        case WM_MBUTTONDOWN:
        case WM_MBUTTONUP:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONUP: {
            if (g_app->connected.load()) {
                bool isDown = (msg == WM_LBUTTONDOWN || msg == WM_MBUTTONDOWN || msg == WM_RBUTTONDOWN);
                int btn = (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP) ? 0 :
                          (msg == WM_MBUTTONDOWN || msg == WM_MBUTTONUP) ? 1 : 2;
                if (isDown) SetCapture(hwnd);
                else if ((wParam & (MK_LBUTTON | MK_MBUTTON | MK_RBUTTON)) == 0 && GetCapture() == hwnd) ReleaseCapture();
                double nx = 0.5, ny = 0.5;
                if (mapClientToVideo(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam), nx, ny)) {
                    g_app->input.sendMouseButton(isDown ? "md" : "mu", btn, nx, ny);
                }
            }
            return 0;
        }
        case WM_MOUSEWHEEL: {
            if (g_app->connected.load()) {
                int delta = GET_WHEEL_DELTA_WPARAM(wParam);
                g_app->input.queueWheel(0, -delta);
            }
            return 0;
        }
        case WM_MOUSEHWHEEL: {
            if (g_app->connected.load()) {
                int delta = GET_WHEEL_DELTA_WPARAM(wParam);
                g_app->input.queueWheel(delta, 0);
            }
            return 0;
        }
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
        case WM_KEYUP:
        case WM_SYSKEYUP: {
            bool isDown = (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN);
            bool isRepeat = ((lParam & (1LL << 30)) != 0) && isDown;
            UINT vk = static_cast<UINT>(wParam);
            UINT scanCode = (static_cast<UINT>(lParam) >> 16) & 0xFF;
            bool isExt = (lParam & (1LL << 24)) != 0;

            // Local viewer hotkeys (ignore auto-repeat)
            if (isDown && !isRepeat) {
                if (vk == VK_F11 && (GetKeyState(VK_RCONTROL) & 0x8000)) {
                    setKeyboardGrab(!g_app->keyboardGrab);
                    showToast(g_app->keyboardGrab
                        ? L"Keyboard Grab: ON (RightCtrl+F11 to release)"
                        : L"Keyboard Grab: OFF");
                    return 0;
                }
                if (vk == VK_F11) {
                    toggleFullscreen(hwnd);
                    return 0;
                }
                if (vk == 'S' && (GetKeyState(VK_CONTROL) & 0x8000) && (GetKeyState(VK_SHIFT) & 0x8000)) {
                    bool cur = g_app->showStats.load();
                    g_app->showStats.store(!cur);
                    {
                        std::lock_guard<std::mutex> lk(g_app->statusMu);
                        g_app->overlayDirty = true;
                    }
                    g_app->frameCv.notify_one();
                    return 0;
                }
                if (vk == 'Q' && (GetKeyState(VK_CONTROL) & 0x8000) && (GetKeyState(VK_SHIFT) & 0x8000)) {
                    PostMessageW(hwnd, WM_CLOSE, 0, 0);
                    return 0;
                }
            }

            if (g_app->connected.load()) {
                const char* code = keymap::vkToDomCode(vk, scanCode, isExt);
                if (code) {
                    keymap::Modifiers m = keymap::queryCurrentModifiers();
                    g_app->input.sendKey(isDown ? "kd" : "ku", code, m);
                }
            }
            // Swallow Alt menu activation so Alt+keys go to Mac cleanly
            return 0;
        }
        case WM_KILLFOCUS: {
            if (g_app->connected.load()) {
                g_app->input.sendControl("release_all");
            }
            return 0;
        }
        case WM_APP_AUTH_FAILED: {
            DestroyWindow(hwnd);
            return 0;
        }
        case WM_CLOSE: {
            setKeyboardGrab(false);
            g_app->stopAll.store(true);
            g_app->pktCv.notify_all();
            g_app->frameCv.notify_all();
            DestroyWindow(hwnd);
            return 0;
        }
        case WM_CREATE: {
            AddClipboardFormatListener(hwnd);
            return 0;
        }
        case WM_APP_SET_CLIPBOARD: {
            std::string text;
            {
                std::lock_guard<std::mutex> clk(g_app->clipMu);
                text = std::move(g_app->pendingSetClipUtf8);
                g_app->pendingSetClipUtf8.clear();
                g_app->lastRemoteClipUtf8 = text;
                g_app->ignoreClipUntilUs = proto::nowMonotonicUs() + 300000ULL;
            }
            if (g_app->clipboardSync.load()) {
                setWindowsClipboardUtf8(hwnd, text);
            }
            return 0;
        }
        case WM_CLIPBOARDUPDATE: {
            if (!g_app->connected.load() || !g_app->clipboardSync.load()) return 0;
            std::string text;
            if (!readWindowsClipboardUtf8(hwnd, text)) return 0;
            if (text.empty() || text.size() > proto::MAX_CLIPBOARD_BYTES) return 0;
            bool shouldSend = false;
            {
                std::lock_guard<std::mutex> clk(g_app->clipMu);
                uint64_t now = proto::nowMonotonicUs();
                if (text == g_app->lastRemoteClipUtf8) {
                    shouldSend = false; // Do NOT echo back text we just received from Mac!
                } else if (now < g_app->ignoreClipUntilUs && text == g_app->pendingSetClipUtf8) {
                    shouldSend = false;
                } else {
                    g_app->lastRemoteClipUtf8 = text;
                    shouldSend = true;
                }
            }
            if (shouldSend) {
                g_app->input.queueRawPacket(proto::MSG_CLIPBOARD_TEXT, std::move(text));
            }
            return 0;
        }
        case WM_APP_CURSOR_REFRESH: {
            POINT pt{};
            if (GetCursorPos(&pt) && ScreenToClient(hwnd, &pt)) {
                RECT rc{};
                GetClientRect(hwnd, &rc);
                if (PtInRect(&rc, pt) && g_app->connected.load()) {
                    SetCursor(g_app->localCursor.load() ? LoadCursorW(nullptr, IDC_ARROW) : nullptr);
                }
            }
            return 0;
        }
        case WM_DESTROY: {
            RemoveClipboardFormatListener(hwnd);
            setKeyboardGrab(false);
            PostQuitMessage(0);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// --- Simple CLI parser ---

void parseCli(ConnectParams& params, bool& autoConnect, bool& startFullscreen, bool& runSelfTest) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return;
    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if ((arg == L"--host" || arg == L"-h") && i + 1 < argc) {
            params.hostPort = wideToUtf8(argv[++i]);
        } else if ((arg == L"--pin" || arg == L"-p") && i + 1 < argc) {
            params.pin = wideToUtf8(argv[++i]);
            if (params.pin.size() == 6) autoConnect = true;
        } else if (arg == L"--fullscreen" || arg == L"-f") {
            startFullscreen = true;
        } else if (arg == L"--selftest") {
            runSelfTest = true;
        }
    }
    LocalFree(argv);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    // Must be called BEFORE creating any windows for crisp 1:1 physical pixel rendering
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    timeBeginPeriod(1);

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        MessageBoxW(nullptr, L"WSAStartup failed.", L"Mac Screen Viewer", MB_ICONERROR);
        return 1;
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    MFStartup(MF_VERSION);

    ConnectParams params;
    params.hostPort = loadSavedHost();
    bool autoConnect = false;
    bool startFullscreen = false;
    bool runSelfTest = false;
    parseCli(params, autoConnect, startFullscreen, runSelfTest);

    if (runSelfTest) {
        // Headless hardware capability self-test: creates hidden window, D3D11 FLIP_DISCARD swapchain,
        // and initializes both HEVC and H.264 Media Foundation hardware decoders.
        WNDCLASSEXW twc{};
        twc.cbSize = sizeof(twc);
        twc.lpfnWndProc = DefWindowProcW;
        twc.hInstance = hInst;
        twc.lpszClassName = L"MacScreenViewerSelfTest";
        RegisterClassExW(&twc);
        HWND tw = CreateWindowExW(0, twc.lpszClassName, L"SelfTest", WS_OVERLAPPEDWINDOW,
                                  0, 0, 1280, 720, nullptr, nullptr, hInst, nullptr);

        std::string report;
        std::string gpuName, renErr;
        D3D11Renderer r;
        if (!r.init(tw, gpuName, renErr)) {
            report += "D3D11 INIT: FAIL (" + renErr + ")\n";
        } else {
            report += "D3D11 INIT: OK (GPU: " + gpuName + ", FLIP_DISCARD + MaxFrameLatency=1)\n";
            for (const char* codec : {"hevc", "h264"}) {
                MfVideoDecoder dec;
                std::string info, err;
                if (dec.init(r.device(), r.context(), codec, 1920, 1080, info, err)) {
                    report += std::string("DECODER ") + codec + ": OK -> " + info + "\n";
                } else {
                    report += std::string("DECODER ") + codec + ": FAIL -> " + err + "\n";
                }
                dec.shutdown();
            }
            r.shutdown();
        }
        if (tw) DestroyWindow(tw);

        FILE* fp = fopen("selftest_report.txt", "wb");
        if (fp) {
            fwrite(report.data(), 1, report.size(), fp);
            fclose(fp);
        }
        MFShutdown();
        CoUninitialize();
        WSACleanup();
        timeEndPeriod(1);
        return 0;
    }

    // Outer loop allows returning cleanly to the Connect dialog if PIN is rejected
    while (true) {
        if (!autoConnect) {
            if (!showConnectDialog(hInst, params)) {
                break;
            }
        }
        autoConnect = false;

        std::string host;
        int port = 8081;
        if (!proto::parseHostPort(params.hostPort, host, port)) {
            params.initialError = "Invalid host address.";
            continue;
        }

        // Register main viewer window class
        static bool viewerClsRegistered = false;
        const wchar_t* kViewerCls = L"MacScreenViewerMainWnd";
        if (!viewerClsRegistered) {
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof(wc);
            wc.lpfnWndProc = ViewerWndProc;
            wc.hInstance = hInst;
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
            wc.lpszClassName = kViewerCls;
            wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
            RegisterClassExW(&wc);
            viewerClsRegistered = true;
        }

        auto app = std::make_unique<AppState>();
        app->hInst = hInst;
        app->host = host;
        app->port = port;
        app->pin = params.pin;
        g_app = app.get();

        // Start with 1280x720 or native monitor size in fullscreen
        int winW = 1280, winH = 720;
        RECT wr{0, 0, winW, winH};
        AdjustWindowRect(&wr, WS_OVERLAPPEDWINDOW, FALSE);
        int sx = static_cast<int>(std::max<LONG>(0, (GetSystemMetrics(SM_CXSCREEN) - (wr.right - wr.left)) / 2));
        int sy = static_cast<int>(std::max<LONG>(0, (GetSystemMetrics(SM_CYSCREEN) - (wr.bottom - wr.top)) / 2));

        std::wstring title = L"Mac Screen Viewer — " + utf8ToWide(host) + L":" + std::to_wstring(port);
        app->hwnd = CreateWindowExW(
            0, kViewerCls, title.c_str(), WS_OVERLAPPEDWINDOW,
            sx, sy, wr.right - wr.left, wr.bottom - wr.top,
            nullptr, nullptr, hInst, nullptr);
        if (!app->hwnd) {
            g_app = nullptr;
            break;
        }

        BOOL dark = TRUE;
        DwmSetWindowAttribute(app->hwnd, 20, &dark, sizeof(dark));

        std::string gpuName, renErr;
        if (!app->renderer.init(app->hwnd, gpuName, renErr)) {
            MessageBoxW(app->hwnd, utf8ToWide(renErr).c_str(), L"D3D11 Init Error", MB_ICONERROR);
            DestroyWindow(app->hwnd);
            g_app = nullptr;
            break;
        }
        app->gpuName = gpuName;

        ShowWindow(app->hwnd, SW_SHOW);
        UpdateWindow(app->hwnd);
        if (startFullscreen) {
            toggleFullscreen(app->hwnd);
            startFullscreen = false;
        }

        // Launch pipeline threads
        app->renderThread = std::thread(renderThreadFunc, app.get());
        app->decodeThread = std::thread(decodeThreadFunc, app.get());
        app->netThread    = std::thread(networkThreadFunc, app.get());
        app->pingThread   = std::thread(pingThreadFunc, app.get());

        // Main UI message pump
        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        // Clean shutdown of all worker threads
        app->stopAll.store(true);
        app->audioEnabled.store(false);
        app->audio.stop();
        app->input.sendControl("release_all");
        app->input.stop();
        {
            std::lock_guard<std::mutex> lk(app->sockMu);
            if (app->activeSock != INVALID_SOCKET) {
                shutdown(app->activeSock, SD_BOTH);
                closesocket(app->activeSock);
                app->activeSock = INVALID_SOCKET;
            }
        }
        app->pktCv.notify_all();
        app->frameCv.notify_all();

        if (app->pingThread.joinable())   app->pingThread.join();
        if (app->netThread.joinable())    app->netThread.join();
        if (app->decodeThread.joinable()) app->decodeThread.join();
        if (app->renderThread.joinable()) app->renderThread.join();

        app->renderer.shutdown();
        bool retryDlg = app->returnToDialog.load();
        if (retryDlg) {
            std::lock_guard<std::mutex> lk(app->authErrMu);
            params.initialError = app->authErrMsg;
            params.pin.clear();
        }
        g_app = nullptr;
        if (!retryDlg) break;
    }

    MFShutdown();
    CoUninitialize();
    WSACleanup();
    timeEndPeriod(1);
    return 0;
}
