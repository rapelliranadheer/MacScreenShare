# macOS Host (`MacScreenShare`) — Build & Setup Guide

Native Swift / SwiftUI menu bar app that creates a virtual extended display, captures it with `ScreenCaptureKit`, hardware-encodes it with `VideoToolbox` (HEVC/H.264), advertises it over Bonjour (`_macscreenshare._tcp`), and accepts remote input via `CGEvent`.

## Requirements
- macOS 14.0+ (Apple Silicon M-series recommended for fastest `VideoToolbox` encoding)
- Full **Xcode** (free from the Mac App Store)

## Build From Source (Xcode)
1. Open `MacScreenShare.xcodeproj` in Xcode.
2. Wait ~20 seconds for Swift Package Manager to fetch `stasel/WebRTC` (`159.0.0`).
3. Select the **`MacScreenShare`** target → **Signing & Capabilities**:
   - Check **Automatically manage signing**.
   - Select your free **Apple ID (Personal Team)** under **Team**.
   - If Xcode says `com.local.MacScreenShare` is unavailable, change **Bundle Identifier** to something unique (e.g. `com.yourname.MacScreenShare`).
   - *Why sign with a Personal Team?* Ad-hoc signing (`Sign to Run Locally`) changes the app hash on every rebuild, forcing macOS to reset your Screen Recording & Accessibility permissions every time.
4. Press **`⌘R`** to build and run.

### Optional: Install Standalone to `/Applications`
Build a **Release** binary from Xcode (**Product → Archive** or CLI):
```bash
xcodebuild -project MacScreenShare.xcodeproj \
  -scheme MacScreenShare \
  -configuration Release \
  -derivedDataPath build \
  -destination "platform=macOS,arch=arm64" build

ditto build/Build/Products/Release/MacScreenShare.app /Applications/MacScreenShare.app
```
Then open `/Applications/MacScreenShare.app` from Spotlight and toggle **Launch at Login** in the menu bar popup.

## Required Permissions (One-Time)
1. **Screen & System Audio Recording** — `System Settings → Privacy & Security → Screen & System Audio Recording` → enable **MacScreenShare** (quit & reopen after enabling).
2. **Accessibility** — `System Settings → Privacy & Security → Accessibility` → enable **MacScreenShare** (allows mouse/scroll/keyboard injection).
3. **Local Network** — click **Allow** when macOS asks for local network access.

## Menu Bar Controls
- **Native Viewer (`<mac-ip>:8081`):** Address for `MacScreenViewer.exe`.
- **Browser Fallback (`http://<mac-ip>:8080`):** Zero-install Chrome/Edge viewer.
- **PIN:** Random 6-digit pairing PIN (click **New** to rotate & disconnect clients).
- **Scale:** `1536×864 HiDPI` (recommended for 1080p Windows @ 125%), `1440×810 HiDPI`, `1920×1080 Native`, `1280×720 HiDPI`.
- **Codec:** `HEVC (Sharper)` or `H.264 (Compat)`.
- **FPS / Mbps:** `60 / 90 / 120 fps`, `25–80 Mbps`.
- **Clipboard Sync:** Two-way plain-text sync (max `256 KB`).
- **Forward Mac Audio to Windows:** Opt-in `48 kHz` stereo PCM audio capture.
- **Zero-Lag Local Cursor (Windows):** Hides Mac's captured cursor and uses Windows' local cursor (keep OFF if your mouse is plugged into the Mac).
- **Map Windows Ctrl → Mac Cmd / Alt → Mac Option:** Natural Windows-keyboard shortcuts on macOS.
- **Launch at Login:** Uses macOS `SMAppService.mainApp`.

## Source Layout
- `App/` — `MacScreenShareApp.swift`, `AppController.swift`, `Info.plist`, `MacScreenShare.entitlements`
- `Display/` — `CGVirtualDisplayPrivate.h`, `Bridging-Header.h`, `VirtualDisplayManager.swift`
- `Capture/` — `ScreenCaptureManager.swift` (video + opt-in audio)
- `Streaming/` — `VideoToolboxEncoder.swift`, `NativeStreamServer.swift`, `PipelineDiagnostics.swift`, `LocalServer.swift`, `WebRTCManager.swift`
- `Input/` — `InputInjector.swift`, `KeyCodeMap.swift`, `ClipboardSyncManager.swift`
- `WebViewer/` — `index.html`, `style.css`, `app.js`
