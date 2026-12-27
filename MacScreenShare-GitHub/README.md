# MacScreenShare

**A free, zero-cloud, local Wi-Fi wireless extended display from macOS → Windows.**

Turn your Windows 11 laptop into a **true second monitor** for your MacBook over your home Wi-Fi — no cables, no dongles, no subscriptions, and **zero internet data used**.

![MacScreenShare Architecture](./assets/architecture-overview.png)

---

## Features

- **True Extended Display (Not Mirroring):** Drag real macOS windows (Figma, Chrome, VS Code, Photoshop, After Effects) straight onto your Windows laptop.
- **Zero Cost & Zero Internet Data:** Runs 100% over your local Wi-Fi LAN (`<mac-ip>` ⇄ `<router-ip>` ⇄ `<windows-ip>`). Uses `0 bytes` of your ISP plan — works even with the fiber/internet cable unplugged.
- **Fast Native Pipeline (Port `8081`):** Direct `VideoToolbox` **HEVC / H.264** encoding on Mac → hardware D3D11 / Media Foundation decoding on Windows (no browser/WebRTC pacing overhead).
- **Zero-Install Browser Fallback (Port `8080`):** Works out of the box in Chrome or Edge on Windows via local WebRTC (`iceServers = []`).
- **Full Mouse, Scroll & Keyboard Control:** Clicking, dragging, right-clicking, double/triple-clicking, scrolling, and typing — with automatic **`Ctrl → Cmd`** and **`Alt → Option`** mapping toggles.
- **HiDPI Resolution Presets:** Match your MacBook & Windows 125% scaling cleanly (`1536×864 HiDPI`, `1440×810 HiDPI`, `1920×1080 Native`, `1280×720 HiDPI`).
- **Daily-Driver Polish:**
  - **Bonjour / mDNS auto-discovery** (`_macscreenshare._tcp.local.`)
  - **Two-way text clipboard sync** (`0x50`)
  - **Opt-in Mac → Windows system audio** (`0x60`, 48 kHz stereo PCM)
  - **Persisted settings** (`UserDefaults`) & **Launch at Login** (`SMAppService`)
  - **6-digit PIN security** (rate-limited, LAN-only)

---

## Does It Use My Internet Data or Paid APIs?

**No.** Every single API is built into macOS/Windows (plus one open-source BSD-3-Clause WebRTC dependency for the browser fallback):

| Layer | Technology | Cost | Cloud / Internet? |
| :--- | :--- | :--- | :--- |
| **Virtual Display** | `CGVirtualDisplay` (private CoreGraphics API) | Free | No |
| **Screen & Audio Capture** | `ScreenCaptureKit` | Free | No |
| **Hardware Encoding (Mac)** | `VideoToolbox` (HEVC / H.264) | Free | No |
| **Networking & Discovery** | `Network.framework` + Bonjour (`_macscreenshare._tcp`) | Free | No (LAN only) |
| **Input Injection** | `CGEvent` / `ApplicationServices` | Free | No |
| **Clipboard & Login** | `NSPasteboard` / `SMAppService` | Free | No |
| **Browser Fallback** | [`stasel/WebRTC`](https://github.com/stasel/WebRTC) (BSD-3-Clause) | Free | No (`iceServers = []`) |
| **Windows Native Viewer** | Win32, Winsock2, D3D11/DXGI, Media Foundation, WASAPI | Free | No |

---

## Repository Layout

```text
MacScreenShare/
├── README.md                    # Overview & quick-start tutorial
├── LICENSE                      # MIT License
├── assets/
│   └── architecture-overview.png
├── mac/                         # macOS host app (Swift / SwiftUI / Xcode)
│   ├── MacScreenShare.xcodeproj
│   ├── MacScreenShare/
│   └── README.md                # macOS build & permissions tutorial
├── windows/                     # Native Windows viewer (MacScreenViewer)
│   └── README.md                # Windows setup & export instructions
└── docs/
    ├── PROTOCOL.md              # Binary port 8081 & WebRTC port 8080 wire protocol
    ├── TROUBLESHOOTING.md       # Permissions, Wi-Fi, HiDPI, and firewall fixes
    └── notes/                   # Original design & optimization specs
```

---

## Quick Start Tutorial (Step by Step)

### Step 1 — Set Up the Mac Host
1. Build and install from [`mac/MacScreenShare.xcodeproj`](./mac/README.md) (or download `MacScreenShare.app` from **Releases** once published).
2. Open **`MacScreenShare.app`** — a display icon appears in your Mac menu bar.
3. Click the menu bar icon and grant the **3 one-time macOS permissions**:
   - **Screen & System Audio Recording** (`System Settings → Privacy & Security`)
   - **Accessibility** (`System Settings → Privacy & Security`)
   - **Local Network** (click **Allow** when prompted)
4. Click **Start Extended Display**.
   - Recommended starting preset: **`1536×864 HiDPI (Match Mac & Win 125%)`**, **`HEVC`**, **`60–120 fps`**, **`25–50 Mbps`**.
   - Click **Displays** to drag the virtual screen to the left or right of your MacBook.
5. Note the **Native Viewer address** (`<mac-ip>:8081`), **Browser Fallback URL** (`http://<mac-ip>:8080`), and **6-digit PIN**.

### Step 2 — Connect From Windows
- **Option A — Native Viewer (`MacScreenViewer.exe`, lowest latency):**
  1. Launch `MacScreenViewer.exe` (see [`windows/README.md`](./windows/README.md)).
  2. Pick your Mac (auto-discovered via Bonjour or enter `<mac-ip>:8081`).
  3. Enter the **6-digit PIN** and press **Connect**.
  4. Press **`F11`** to toggle borderless fullscreen.
- **Option B — Browser Fallback (zero install on Windows):**
  1. Open **Chrome** or **Edge** on Windows and visit `http://<mac-ip>:8080`.
  2. Enter the **6-digit PIN** and click **Fullscreen**.

### Step 3 — Drag a Window Over & Use It
- Drag any window (browser tab, Figma, VS Code, etc.) off the edge of your MacBook screen onto the extended display.
- Use mouse, scroll, drag, and shortcuts (`Ctrl+C/V/X/T/W/Z` → `Cmd+...` on Mac).

---

## Documentation

- [macOS Host Build & Permissions Guide](./mac/README.md)
- [Windows Viewer Setup & Contribution Guide](./windows/README.md)
- [Wire Protocol Specification (`8081` Binary + `8080` WebRTC)](./docs/PROTOCOL.md)
- [Troubleshooting (Permissions, Lag, Wi-Fi, HiDPI)](./docs/TROUBLESHOOTING.md)

---

## Known Limitations
- **Mac → Windows only** (Windows → Mac would require a separate Windows `IddCx` indirect display driver).
- **Private macOS API (`CGVirtualDisplay`):** Because `CGVirtualDisplay` is private and App Sandbox must be disabled for `CGEvent` input injection, this app cannot be distributed on the Mac App Store — build/run locally.
- **Router AP isolation:** Public/hotel/corporate Wi-Fi may block laptop-to-laptop traffic; use a home Wi-Fi network.
- **Browser shortcuts:** In the port `8080` browser fallback, Windows reserves `Alt+Tab` and the `Win` key. Use the native Windows viewer for full keyboard capture.

---

## Acknowledgements & Open-Source References
- [`Stengo/DeskPad`](https://github.com/Stengo/DeskPad) (MIT) — reference for `CGVirtualDisplay` declarations on macOS.
- [`stasel/WebRTC`](https://github.com/stasel/WebRTC) (BSD-3-Clause) — prebuilt `WebRTC.xcframework` for the optional browser fallback.
- [`pavlobu/deskreen`](https://github.com/pavlobu/deskreen) & [`peetzweg/opendisplay`](https://github.com/peetzweg/opendisplay) — architectural inspiration.

---

## License
Released under the [MIT License](./LICENSE).
