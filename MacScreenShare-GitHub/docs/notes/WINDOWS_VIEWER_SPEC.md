# Native Windows Viewer (`.exe`) — Phase 3 Handoff Spec

> **Purpose:** Complete protocol blueprint for building the ultra-low-latency **native Windows viewer** that connects directly to the Mac Host's `VideoToolbox` HEVC/H.264 server (**no browser, no WebRTC pacing overhead**). Drop this file into **Antigravity on your Windows laptop** to build it immediately.

---

## 1. Mac Host Connection Details (Verified Working)

| Item | Value |
| :--- | :--- |
| **Mac LAN IP (default)** | `<mac-ip>` *(shown live in Mac menu bar under **Native Viewer**)* |
| **Native TCP Port** | **`8081`** (`TCP_NODELAY` enabled, `interactiveVideo` QoS) |
| **Auth** | 6-digit PIN shown in the Mac menu bar (rate-limited: 5 failures / 30 s) |
| **Default Video Codec** | **HEVC (H.265 Main, 8-bit, Rec.709, Annex-B)** — optional **H.264 High** toggle on Mac |
| **Default Stream** | `1920 × 1080` @ **`120 fps`**, **`50 Mbps`** (adjustable `25–80 Mbps`, `60/90/120 fps` on Mac) |
| **Frame Properties** | `RealTime = true`, **`AllowFrameReordering = false` (zero B-frames)**, **`MaxFrameDelayCount = 0`** |
| **Browser Fallback** | Existing WebRTC viewer still runs on `http://<mac-ip>:8080` |

### Verified Windows Hardware (Target Machine)
- **OS:** Windows 11 Build `26100` (64-bit)
- **Panel:** `1920 × 1080` @ **144 Hz** (125% DPI scaling → `1536 × 864` logical)
- **GPUs:** **NVIDIA GeForce RTX 3050 Laptop GPU** + **AMD Radeon(TM) Graphics** (both hardware-decode HEVC Main and H.264 High cleanly at 1080p120!)
- **Wi-Fi:** Realtek RTL8852AE WiFi 6 (`5 GHz`, Ch 44, `1201 Mbps` link)
- **Tools installed:** `.NET`, `Node.js`, `Python`, `winget`

---

## 2. Wire Protocol (Single `TCP_NODELAY` Socket on Port `8081`)

### Packet Header (13 bytes, Big-Endian)
Every message in **both directions** uses this exact binary header:

```text
Offset  Size  Field         Description
------  ----  ------------  ----------------------------------------------------
0       1     msgType       Message type enum (see below)
1       4     payloadLen    uint32 BE — byte length of payload following header
5       8     timestampUs   uint64 BE — microseconds timestamp (PTS or ping ts)
13      N     payload       Raw payload bytes
```

### Message Types

| Byte | Name | Direction | Payload |
| :--- | :--- | :--- | :--- |
| `0x01` | `AUTH_REQ` | Win → Mac | UTF-8 JSON: `{ "pin": "123456" }` |
| `0x02` | `AUTH_OK` | Mac → Win | UTF-8 JSON config (see below). Immediately followed by an IDR keyframe! |
| `0x03` | `AUTH_ERR` | Mac → Win | UTF-8 JSON: `{ "error": "Invalid PIN" }` (Mac closes socket) |
| `0x10` | `VIDEO_KEYFRAME` | Mac → Win | Raw **Annex-B** access unit (`00 00 00 01` start codes). Contains **VPS/SPS/PPS** (HEVC) or **SPS/PPS** (H.264) + **IDR** slice. |
| `0x11` | `VIDEO_FRAME` | Mac → Win | Raw **Annex-B** P-frame access unit (`00 00 00 01` start codes). No B-frames. |
| `0x20` | `INPUT_JSON` | Win → Mac | UTF-8 JSON input event (exact contract below) |
| `0x30` | `CONFIG_UPDATE` | Mac → Win | UTF-8 JSON sent when Mac user changes codec / resolution / FPS / bitrate / cursor mode live |
| `0x40` | `PING` | Win → Mac | Empty payload; put current monotonic µs in `timestampUs` |
| `0x41` | `PONG` | Mac → Win | Empty payload; echoes client's `timestampUs` for exact LAN RTT measurement |

### `AUTH_OK` / `CONFIG_UPDATE` JSON
```json
{
  "codec": "hevc",
  "width": 1920,
  "height": 1080,
  "logicalWidth": 1920,
  "logicalHeight": 1080,
  "fps": 120,
  "bitrateMbps": 50,
  "localCursor": false
}
```
> **Important:** If `codec`, `width`, or `height` changes in `CONFIG_UPDATE`, reinitialize the hardware decoder and wait for the next `0x10` (`VIDEO_KEYFRAME`).

### `INPUT_JSON` (`0x20`) Events
Exact same schema as the browser viewer (already handled by `InputInjector.swift` on Mac):

```json
{ "t": "mm", "x": 0.512, "y": 0.334 }
{ "t": "md", "b": 0, "x": 0.512, "y": 0.334 }
{ "t": "mu", "b": 0, "x": 0.512, "y": 0.334 }
{ "t": "wh", "dx": 0, "dy": -120 }
{ "t": "kd", "code": "Space", "mods": { "ctrl": false, "shift": false, "alt": false, "meta": false } }
{ "t": "ku", "code": "Space", "mods": { "ctrl": false, "shift": false, "alt": false, "meta": false } }
{ "t": "ctrl", "action": "request_keyframe" }
{ "t": "ctrl", "action": "release_all" }
```

- **Coordinates:** Normalized `[0.0 .. 1.0]` relative to the **rendered video content rect** (handle letterboxing if window aspect ≠ `16:9`, and be DPI-aware / Per-Monitor V2 so 125% scaling maps 1:1 to physical pixels!).
- **Buttons (`b`):** `0` = left, `1` = middle, `2` = right.
- **Key codes (`code`):** DOM `KeyboardEvent.code` strings (e.g., `"KeyC"`, `"Space"`, `"Enter"`, `"Tab"`, `"Backspace"`, `"ArrowLeft"`, `"ShiftLeft"`, `"ControlLeft"`, `"AltLeft"`, `"MetaLeft"`). Map Windows Virtual-Key (`VK_*`) / scan codes to those exact strings.
- **On window focus loss / disconnect:** Send `{ "t": "ctrl", "action": "release_all" }` so no mouse button or modifier gets stuck mid-drag in Figma/Illustrator/Photoshop!

---

## 3. Recommended Windows Viewer Stack (Fastest & Lowest Latency)

### Best Choice: **Native C++ (Win32 + D3D11 + Media Foundation MFT Hardware Decode)** — *or* **`.NET 8` + Vortice/SharpDX + FFmpeg/D3D11VA**
Pick whichever compiles fastest on the Windows laptop:
1. **Option A (Fastest to ship with zero external codecs):** **C++20 / Win32 / D3D11 / DXGI Flip-Model SwapChain (`DXGI_SWAP_EFFECT_FLIP_DISCARD`, `MAXIMUM_FRAME_LATENCY = 1`) + Media Foundation (`MFT` hardware HEVC/H.264 decoder with `CODECAPI_AVLowLatencyMode = TRUE`)**
   - Uses `mfplat.lib`, `mfuuid.lib`, `d3d11.lib`, `dxgi.lib`, `ws2_32.lib` — **all built into Windows 11**.
   - **Zero CPU pixel copy:** decoded `ID3D11Texture2D` NV12 surface renders directly via a tiny HLSL pixel shader (Rec.709 NV12→RGB) straight to the 144 Hz swap chain!
   - **Low-latency flags:**
     - `TCP_NODELAY = 1` + large `SO_RCVBUF` (e.g., 4 MB)
     - `CODECAPI_AVLowLatencyMode = TRUE` on the Media Foundation decoder MFT
     - `DXGI_SWAP_EFFECT_FLIP_DISCARD` + `SetMaximumFrameLatency(1)` + `Present(0, 0)` (or `WAITABLE_OBJECT` frame-latency wait)
     - Never queue more than 1 frame before rendering — always display the **newest** decoded frame immediately!
2. **Option B (If C++ Build Tools aren't installed yet):** **`.NET 8` (already installed!) + `FFmpeg` (`hevc` / `h264` with `d3d11va` or `cuda` low-delay flags: `AV_CODEC_FLAG_LOW_DELAY`) + D3D11 / SDL2 / WPF swapchain**.

---

## 4. Must-Have Designer Features for v1
1. **Tiny Connection Dialog:** Host IP (default `<mac-ip>:8081`, remembered on disk), 6-digit PIN input, **Connect** button.
2. **True Borderless Fullscreen** (`F11` toggles borderless fullscreen ↔ windowed; `Esc` stays forwarded to Mac for Figma/Photoshop/Illustrator!).
3. **Per-Monitor DPI Awareness V2** (`SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)`) so `1920 × 1080` renders 1:1 with zero Windows scaling blur.
4. **Full Keyboard Capture + `Ctrl → Cmd` / `Alt → Option` compatibility:** Send physical keys (optional low-level `WH_KEYBOARD_LL` hook in fullscreen so `Alt+Tab` and `Win` key can also be forwarded or toggled with a hotkey like `RightCtrl+F11`!).
5. **Coalesce `WM_MOUSEMOVE` / `WM_MOUSEWHEEL` cleanly** on the sender thread (flush latest mouse move right before every button/key event so Figma `Space + drag` and fast vector edits never race!).
6. **Subtle Stats Overlay (toggle with `Ctrl+Shift+S`):** `HEVC · 1920×1080 · 118 fps · 48 Mbps · RTT 1.8 ms · Decode 2.4 ms`.
7. **Auto-Reconnect / Clean Error Banner** if Mac restarts or changes PIN.

---

## 5. Quick Start Prompt for Antigravity on Windows

Copy this folder's `WINDOWS_VIEWER_SPEC.md` to your Windows laptop and tell Antigravity:
> "Read `WINDOWS_VIEWER_SPEC.md`. Check what C++/Build Tools, `.NET`, and FFmpeg tools are installed on this Windows machine, then build the minimal native low-latency Windows viewer connecting to `<mac-ip>:8081` using hardware HEVC/H.264 decoding (`AVLowLatencyMode`, `TCP_NODELAY`, `FLIP_DISCARD`, Per-Monitor DPI V2, borderless fullscreen, and full mouse/scroll/keyboard forwarding)."
