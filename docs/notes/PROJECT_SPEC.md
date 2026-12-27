# Mac → Windows Wireless Extended Display — Project Spec

![Mac to Windows Wireless Extended Display Architecture](./architecture-overview.png)

> **Purpose:** Complete handoff blueprint for building a free, local Wi-Fi-only **extended display** from **macOS → Windows** with full **Windows keyboard & mouse control**. Drop this folder (this file + `architecture-overview.png`) into **Antigravity on your Mac** to start building immediately.

---

## 1. Goal & Scope

### In Scope (Build Now)
- **Direction:** **Mac → Windows only** (do **not** build Windows → Mac yet).
- **True Extended Display (not mirroring):** macOS must treat the Windows laptop as a real second monitor so you can drag tabs/windows onto it.
- **No Physical Cables / Zero Cost:** Runs strictly over the same local Wi-Fi network (no cloud, no paid services, no dongles).
- **Full Keyboard & Mouse Control from Windows:** Clicking, dragging, right-clicking, scrolling, and typing on the Windows laptop must work directly inside whatever Mac window/tab is placed on the extended screen.
- **Nice Visual Quality:** Crisp text (proper 16:9 resolution + HiDPI awareness), low latency, 60 fps baseline (room to experiment with higher refresh rates since the Windows panel is 144 Hz).
- **Reuse Open Source:** Prefer reusing proven open-source code/patterns rather than reinventing low-level pieces.

### Out of Scope for v1 (Later Phases)
- Windows → Mac streaming (requires a Windows Indirect Display Driver / `IddCx`).
- Audio forwarding & clipboard sync (optional nice-to-have later).
- Native Windows `.exe` viewer (build in Phase 3 **after** the Mac Host + browser viewer works smoothly).

---

## 2. Verified Windows Side (Known Hardware & Environment)

These details were inspected directly from the target Windows laptop:

| Component | Detected Value | Why It Matters |
| :--- | :--- | :--- |
| **OS** | Microsoft Windows 11 Home Single Language (Build `26100`, 64-bit) | Modern WebRTC / WebCodecs + Edge/Chrome fullscreen support |
| **Physical Display** | `1920 × 1080` (16:9) @ **144 Hz** | Set Mac virtual display to `16:9` (`1920 × 1080` native, or HiDPI logical scaling matching 16:9) |
| **Windows DPI Scaling** | **125%** (`AppliedDPI: 120`, logical bounds `1536 × 864`) | Account for `window.devicePixelRatio` (`1.25`) in the web viewer so coordinates & canvas crispness are exact |
| **GPUs** | **AMD Radeon(TM) Graphics** (driving internal display) + **NVIDIA GeForce RTX 3050 Laptop GPU** | Hardware H.264/HEVC decoding is fast on both GPUs; smooth 60–144 fps playback |
| **Wi-Fi Adapter & Link** | **Realtek RTL8852AE WiFi 6 (802.11ax)** — **5 GHz**, Channel 44, **1201 Mbps** Tx/Rx, **93% signal** | Excellent headroom for high-bitrate 1080p 60 fps (~15–30 Mbps) with low jitter |
| **Installed Browsers** | **Microsoft Edge** and **Google Chrome** | Phase 1 browser viewer works out of the box with zero install |
| **Dev Tools Found** | `.NET`, `Node.js` (`v24.19.0`), `Python`, `winget` (`git` not currently on `PATH`) | Ready for a native Windows viewer later (`.NET` / WPF / WinUI / WebView2 / C++) |

### What Will Live on Windows
- **Phase 1 (Fastest MVP — zero install):**
  - Open `http://<mac-ip>:<port>` in **Chrome** or **Edge** on Windows.
  - Enter the one-time **4–6 digit PIN** shown on the Mac app.
  - Click **Fullscreen** → see the Mac's extended virtual display live.
  - Use the Windows **mouse, trackpad, scroll wheel, and keyboard** inside that fullscreen view.
  - **Known browser limitation:** Windows OS-level shortcuts like `Alt+Tab` and the `Win` key are captured by Windows itself while inside a browser tab. Normal typing, mouse actions, scrolling, and mapped shortcuts (`Ctrl+C/V/X/A/Z/T/W/L/F/S` → `Cmd+...`) work cleanly.
- **Phase 3 (Optional Native Windows Viewer `.exe`):**
  - Built in this Windows workspace later once the Mac Host protocol is proven.
  - Adds: mDNS/Bonjour auto-discovery (no IP typing), borderless fullscreen, hardware-accelerated decode (Media Foundation / D3D11 or embedded Chromium/WebView2), low-level keyboard hook for OS shortcuts, clean reconnect, and optional 120/144 Hz mode.

---

## 3. Mac Side (What Needs to Be Built & Checked First)

> **Build directly on the Mac** using Antigravity + Xcode. macOS frameworks (`CGVirtualDisplay`, `ScreenCaptureKit`, `VideoToolbox`, `CGEvent`) cannot be compiled or tested on Windows.

### First Checks to Run on the Mac (Before Writing Code)
1. macOS version and chip (Apple Silicon M-series vs. Intel).
2. Whether **full Xcode** is installed (`xcodebuild -version`) or only Command Line Tools (`xcode-select -p`).
   - Full Xcode (free from Mac App Store, ~10–15 GB) is recommended for app bundle signing, `Info.plist`, entitlements, and clean permission prompts.
3. Mac Wi-Fi band & link speed (confirm both laptops are on the same 5 GHz Wi-Fi network without AP isolation).

### Core Mac Host App Components (Swift / SwiftUI Menu Bar App)

| Module | Recommended API / Tech | Purpose |
| :--- | :--- | :--- |
| **Virtual Display** | `CGVirtualDisplay` (private CoreGraphics API, Obj-C/Swift bridging header) | Creates a real software second monitor matching the Windows screen (`1920 × 1080`, 16:9, configurable 60 Hz / HiDPI toggle). |
| **Screen Capture** | `ScreenCaptureKit` (`SCStream`, `SCContentFilter` targeting the virtual `CGDirectDisplayID`) | Captures **only** the virtual display at 60 fps with minimal CPU/battery overhead. |
| **Hardware Encoding** | `VideoToolbox` (`VTCompressionSession`, H.264 Low-Latency / Real-Time profile; HEVC optional) | Hardware-encodes frames with near-zero latency, tuned bitrate (e.g., 10–30 Mbps slider), IDR keyframe on demand. |
| **Local Web Server + Signaling** | `Network.framework` (`NWListener`) or lightweight embedded HTTP/WebSocket server | Serves the embedded HTML/JS/CSS viewer UI to Windows + handles PIN pairing and WebRTC SDP/ICE signaling over LAN. |
| **Transport (Video + Input)** | **WebRTC** (preferred) — encrypted video track + ordered/unordered `RTCDataChannel` for mouse/keyboard | One local encrypted connection carries **both** low-latency video and instant input events with automatic Wi-Fi jitter handling. |
| **Input Injection** | `CGEvent` (Accessibility API) | Injects mouse move, left/right/middle click, drag, scroll wheel, and keyboard events mapped accurately to the virtual display's global bounds (`CGDisplayBounds(virtualDisplayID)`). |
| **Pairing & Security** | One-time random 4–6 digit PIN + session token (plus LAN-only bind) | Prevents other devices on shared Wi-Fi from viewing or controlling the Mac. |
| **Menu Bar UI** | SwiftUI `MenuBarExtra` (or tiny window) | Shows virtual display toggle, resolution/HiDPI/FPS/bitrate picker, local URL (`http://<mac-ip>:<port>`), current PIN, connection status, and `Ctrl → Cmd` toggle. |

### Open-Source References to Inspect / Reuse
- **[Stengo/DeskPad](https://github.com/Stengo/DeskPad)** (MIT, Swift) — Clean, minimal reference for creating and managing a `CGVirtualDisplay` on macOS.
- **[peetzweg/opendisplay](https://github.com/peetzweg/opendisplay)** — Reference for Bonjour/Wi-Fi discovery and low-latency H.264 streaming from a Mac virtual display.
- **[pavlobu/deskreen](https://github.com/pavlobu/deskreen)** — Reference for serving a local web-browser secondary display over Wi-Fi.
- **WebRTC on Apple platforms:** Official `WebRTC` Swift package / prebuilt `WebRTC.xcframework` (e.g., `stasel/WebRTC`).
- *(Why not stock `LizardByte/Sunshine` on Mac? Its macOS host is still experimental and lacks seamless `CGVirtualDisplay` lifecycle + Windows-to-Mac shortcut mapping out of the box.)*

> **Alternative Transport Fallback:** If embedding `WebRTC.xcframework` slows down initial prototyping, a super fast Phase 1 fallback is **WebSocket + WebCodecs (`VideoDecoder`)** in Chrome/Edge (both support H.264 WebCodecs natively) paired with a WebSocket input channel. **Important:** On plain `http://<lan-ip>`, some browsers restrict certain APIs — WebCodecs works in secure contexts (`https://` with self-signed cert or Edge/Chrome flags), whereas **WebRTC `RTCPeerConnection` works smoothly on LAN `http://`**. Verify this early when choosing transport!

---

## 4. Recommended Wire Protocol (Shared Contract for Phase 1 & Phase 3)

Designing this cleanly now means the **Phase 3 native Windows viewer** can plug straight into the Mac Host with zero Mac changes:

### Video Stream
- **Codec:** H.264 (Baseline/Main/High, low-latency profile, no B-frames, `kVTCompressionPropertyKey_RealTime = true`).
- **Resolution presets (16:9 matching Windows laptop):**
  - `1920 × 1080` @ 60 fps (default, crisp native 1:1 pixels)
  - `1920 × 1080` **HiDPI** (`3840 × 2160` backing → `1920 × 1080` logical — optional sharper text mode if bandwidth/CPU permits)
  - `1536 × 864` @ 60 fps (matches Windows 125% logical size if preferred)
  - `1280 × 720` @ 60 fps (fallback for weak Wi-Fi)
- **Bitrate:** Default `15 Mbps`, adjustable `5–35 Mbps` (plenty on 1201 Mbps Wi-Fi 6).
- **Cursor:** Option to either include cursor in `ScreenCaptureKit` stream (`showsCursor = true`) **or** hide captured cursor and draw local cursor on Windows for zero pointer lag.

### Input DataChannel (JSON Messages, Normalized Coordinates)
Sending **normalized `[0.0 .. 1.0]` coordinates** keeps input accurate regardless of Windows 125% DPI scaling, browser zoom, or letterboxing:

```json
{ "t": "mm", "x": 0.512, "y": 0.334 }
{ "t": "md", "b": 0, "x": 0.512, "y": 0.334 }
{ "t": "mu", "b": 0, "x": 0.512, "y": 0.334 }
{ "t": "wh", "dx": 0, "dy": -120 }
{ "t": "kd", "code": "KeyC", "mods": { "ctrl": true, "shift": false, "alt": false, "meta": false } }
{ "t": "ku", "code": "KeyC", "mods": { "ctrl": true, "shift": false, "alt": false, "meta": false } }
{ "t": "ctrl", "action": "request_keyframe" }
```

- **Mac coordinate mapping:**
  - Read the virtual display's current global rect: `let rect = CGDisplayBounds(virtualDisplayID)`.
  - `globalX = rect.origin.x + x * rect.width`
  - `globalY = rect.origin.y + y * rect.height`
  - Post `CGEvent(mouseEventSource:..., mouseType:..., mouseCursorPosition: CGPoint(x: globalX, y: globalY), mouseButton:...)`.
- **Keyboard mapping toggle (`Ctrl → Cmd`):**
  - Use DOM `KeyboardEvent.code` (physical key code, e.g. `KeyC`, `ArrowLeft`, `Enter`) mapped to macOS `CGKeyCode`.
  - When `Ctrl → Cmd` is enabled: Windows `Ctrl` maps to macOS `.maskCommand` (`Cmd`) for familiar copy/paste/new-tab workflows.
  - Also map Windows `Alt` → macOS `Option` (configurable).

### Security & Pairing Flow
1. Mac starts a server on a local port (e.g., `8443` or `8080`) bound to LAN interfaces and displays a random **6-digit PIN** + clickable/copyable URL (`http://<mac-ip>:<port>`).
2. Windows opens the URL and submits the PIN.
3. Mac validates the PIN (rate-limited), issues a session token, and upgrades to WebRTC (DTLS-SRTP encrypted by default).
4. Optional: **Disconnect** button on Mac immediately tears down the session and destroys the virtual display.

---

## 5. Required Permissions & Key Gotchas

### macOS Permissions (Must Grant Once)
1. **Screen & System Audio Recording** — Required for `ScreenCaptureKit` to capture the virtual display.
2. **Accessibility** — Required for `CGEvent` to inject mouse and keyboard events.
3. **Local Network** — Allow the app to accept incoming connections from devices on the same Wi-Fi (macOS Sequoia+).

### Important Technical Gotchas
- **`CGVirtualDisplay` is a private API:** Cannot be distributed on the Mac App Store (not an issue for personal local builds). Disable App Sandbox so `CGVirtualDisplay` and `CGEvent` work properly.
- **No physical Mac display stealing:** Do **not** make the virtual display the primary display (`Main Display`); keep the Mac's built-in screen primary and position the virtual display to the left/right in macOS Display Settings.
- **Sleep / Clamshell:** Prevent idle display sleep while an active extended session is running (`IOPMAssertion` / `ProcessInfo.beginActivity`) so the virtual stream doesn't freeze.
- **Router AP Isolation:** Home Wi-Fi works normally (5 GHz Wi-Fi 6 verified at 1201 Mbps on Windows). Corporate/hotel/guest Wi-Fi may block laptop-to-laptop traffic.
- **Windows DPI (`125%`):** Compute normalized mouse `(x, y)` strictly against the rendered `<video>` element's actual content rect (`getBoundingClientRect()`, accounting for `object-fit: contain` letterboxing) so clicks never drift.
- **Browser `keydown` handling:** Call `e.preventDefault()` on Tab, Space, Arrow keys, Backspace, and `Ctrl+...` shortcuts inside the focused viewer so Chrome/Edge doesn't scroll the page or open new Windows browser tabs instead of sending them to the Mac.
- **No `git` on Windows yet:** Install Git on Windows later (`winget install Git.Git`) if syncing this project via GitHub between Mac and Windows.

---

## 6. Phased Build Plan

| Phase | Deliverable | Where Built |
| :--- | :--- | :--- |
| **Phase 1 — MVP** | Mac Swift app creating a `1920 × 1080` `CGVirtualDisplay`, capturing with `ScreenCaptureKit`, encoding H.264 with `VideoToolbox`, serving a PIN-protected WebRTC browser viewer with full mouse/scroll/keyboard (`Ctrl → Cmd`) via `DataChannel` | **Mac (Antigravity + Xcode)** |
| **Phase 2 — Polish** | HiDPI/resolution/FPS/bitrate controls, menu bar UI, cursor-lag optimization, clean reconnect, mDNS/Bonjour discovery, and `1080p @ 60→120 fps` testing | **Mac** |
| **Phase 3 — Native Windows Viewer** | Lightweight Windows `.exe` consuming the same protocol with auto-discovery, borderless fullscreen, OS shortcut forwarding (`Alt+Tab` etc.), and zero browser chrome | **Windows (this workspace)** |
| **Phase 4 — Optional** | Audio forwarding, clipboard sync, and (only if ever needed) Windows → Mac using an open-source `IddCx` virtual display driver | **Both** |

---

## 7. Quick Start on Mac

1. Install **Xcode** from the Mac App Store (free, open once to accept license) — or start with `xcode-select --install` first.
2. Copy this folder (`PROJECT_SPEC.md` + `architecture-overview.png`) onto your Mac and open it in **Antigravity on Mac**.
3. Tell Antigravity:
   > "Read `PROJECT_SPEC.md`. First check my macOS version, chip (Apple Silicon vs Intel), and Xcode/toolchain status. Then inspect the `CGVirtualDisplay` pattern from `Stengo/DeskPad` and propose a minimal file layout and build plan for **Phase 1** before writing code."
4. Build & run the Mac app, grant **Screen Recording**, **Accessibility**, and **Local Network** permissions.
5. On this Windows laptop, open the displayed `http://<mac-ip>:<port>` URL in Chrome or Edge, enter the PIN, click **Fullscreen**, drag a Mac window over, and test keyboard + mouse!
