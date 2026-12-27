# Mac Screen Viewer (Windows Native Client)

Ultra-low-latency native Windows 11 viewer (`C++20` / Win32 / D3D11 / Media Foundation) for streaming a Mac host over LAN with hardware HEVC / H.264 decoding, zero browser/WebRTC overhead, Bonjour auto-discovery, two-way clipboard sync, and optional system audio playback.

> **Binary Releases:** Prebuilt `MacScreenViewer.exe` binaries are uploaded under **GitHub → Releases** (do not commit `.exe` files into the source tree).
>
> **Zero-Install Fallback:** Open Chrome or Edge and visit `http://<mac-ip>:8080`, enter the 6-digit PIN from the Mac menu bar, and click **Fullscreen**.
>
> See [`../docs/PROTOCOL.md`](../docs/PROTOCOL.md) for the full wire protocol specification.

---

## Features

- **Hardware-Accelerated Decoding:** Media Foundation MFT (`HEVC` / `H.264`) bound directly to D3D11 via `IMFDXGIDeviceManager` with zero-copy GPU NV12 ping-pong buffers and `MF_LOW_LATENCY` / `CODECAPI_AVLowLatencyMode`.
- **Ultra-Low-Latency Display:** `DXGI_SWAP_EFFECT_FLIP_DISCARD`, `SetMaximumFrameLatency(1)`, `DXGI_PRESENT_ALLOW_TEARING` when supported, Rec.709 / BT.601 NV12 → RGB HLSL shader, Per-Monitor DPI Awareness V2, and borderless fullscreen.
- **Low-Latency Networking:** Single `TCP_NODELAY` socket (default port `8081`), 13-byte big-endian binary header, 6-digit PIN auth, and live RTT `PING`/`PONG` measurement.
- **Bonjour / mDNS Discovery:** Automatically discovers `_macscreenshare._tcp.local.` hosts on your LAN using built-in Windows `dnsapi.dll` (`DnsServiceBrowse` / `DnsServiceResolve`). Manual `IP:Port` fallback is supported and remembered in `%APPDATA%\MacScreenViewer\config.ini`.
- **Full Input Forwarding:** Coalesced mouse move (240 Hz cap, flushed immediately ahead of clicks/keys), smooth scroll wheel, full `VK_*` → DOM `KeyboardEvent.code` mapping, optional `WH_KEYBOARD_LL` keyboard grab, and automatic `release_all` on focus loss or disconnect.
- **Two-Way Text Clipboard Sync (`0x50`):** UTF-8 plain text up to `256 KB` via `CF_UNICODETEXT` with echo suppression (active when enabled by the host).
- **Mac → Windows Audio Playback (`0x60`):** Optional uncompressed `48 kHz` stereo `s16le` PCM playback via event-driven shared-mode WASAPI with a bounded `~80 ms` ring buffer (drops oldest samples on overflow so audio never drifts behind video).
- **Zero External Runtime Dependencies:** Links only against built-in Windows system DLLs and UCRT.

---

## Controls & Hotkeys

| Shortcut | Action |
| :--- | :--- |
| **`F11`** | Toggle borderless fullscreen ↔ windowed (`Esc` is forwarded to the Mac) |
| **`Ctrl + Shift + S`** | Toggle live stats overlay (`rx` / `ren` fps, `Mbps`, `gap`, `q`, `drop`, `RTT`, `Dec`, `Clip`, `Audio`) |
| **`RightCtrl + F11`** | Toggle low-level keyboard grab (forwards `Alt+Tab` / `Win` key to the Mac) |
| **`Ctrl + Shift + Q`** | Quit viewer |

### Command-Line Flags (Optional)
```powershell
.\MacScreenViewer.exe --host 192.168.1.100:8081 --pin 123456 --fullscreen
.\MacScreenViewer.exe --selftest
```

---

## Build from Source (Windows 11)

No Visual Studio IDE or external codecs required — uses portable **LLVM-MinGW** (UCRT):

```powershell
# 1. Install LLVM-MinGW (one time, no admin required)
winget install --id MartinStorsjo.LLVM-MinGW.UCRT --source winget --scope user

# 2. Build MacScreenViewer.exe
powershell -ExecutionPolicy Bypass -File .\build.ps1
```

This produces a standalone `MacScreenViewer.exe` linked only against Windows system libraries (`ws2_32`, `dnsapi`, `d3d11`, `dxgi`, `d3dcompiler`, `dwmapi`, `mfplat`, `mfuuid`, `mf`, `ole32`, `uuid`, `gdi32`, `user32`, `shell32`, `winmm`, `comctl32`).

### Hardware Self-Test
```powershell
.\MacScreenViewer.exe --selftest
Get-Content .\selftest_report.txt
```
Verifies D3D11 `FLIP_DISCARD` swap chain creation and hardware HEVC/H.264 Media Foundation decoder initialization on your GPU.

---

## Project Structure

| File | Purpose |
| :--- | :--- |
| `main.cpp` | Win32 UI, Bonjour connect dialog, network/decode/render threads, input & clipboard sync |
| `protocol.h` | 13-byte BE wire header, message types, low-latency TCP connect, minimal JSON helpers |
| `decoder.h` | Media Foundation hardware HEVC/H.264 decoder with zero-copy D3D11 ping-pong surfaces |
| `renderer.h` | D3D11 `FLIP_DISCARD` renderer, NV12 → RGB HLSL shader, cached stats/banner overlay |
| `keymap.h` | Win32 virtual-key / scan-code → DOM `KeyboardEvent.code` mapping |
| `discovery.h` | Built-in Windows mDNS / Bonjour browser for `_macscreenshare._tcp.local.` |
| `audio.h` | Event-driven shared-mode WASAPI PCM renderer (`48 kHz` stereo `s16le`) |
| `app.manifest` / `app.rc` | Per-Monitor DPI Awareness V2 manifest resource |
| `build.ps1` | One-command build script using LLVM-MinGW `clang++` |

---

## Wire Protocol Summary (TCP Port `8081`)

Every packet in both directions uses a 13-byte big-endian header:

```text
Offset  Size  Field        Description
0       1     msgType      Message type ID
1       4     payloadLen   uint32 BE byte length of payload
5       8     timestampUs  uint64 BE monotonic microseconds timestamp
13      N     payload      Raw payload bytes
```

| Byte | Name | Direction | Description |
| :--- | :--- | :--- | :--- |
| `0x01` | `AUTH_REQ` | Win → Mac | `{ "pin": "123456" }` |
| `0x02` | `AUTH_OK` | Mac → Win | Stream config JSON (followed by IDR keyframe) |
| `0x03` | `AUTH_ERR` | Mac → Win | `{ "error": "..." }` |
| `0x10` | `VIDEO_KEYFRAME` | Mac → Win | Annex-B IDR access unit (with VPS/SPS/PPS or SPS/PPS) |
| `0x11` | `VIDEO_FRAME` | Mac → Win | Annex-B P-frame access unit (no B-frames) |
| `0x20` | `INPUT_JSON` | Win → Mac | Mouse, wheel, keyboard, and control events JSON |
| `0x30` | `CONFIG_UPDATE` | Mac → Win | Live config updates (codec, size, cursor, clipboard, audio) |
| `0x40` / `0x41` | `PING` / `PONG` | Both | Empty payload, echoed timestamp for LAN RTT |
| `0x50` | `CLIPBOARD_TEXT` | Both | UTF-8 plain text (max `256 KB`) |
| `0x60` | `AUDIO_PCM` | Mac → Win | `48 kHz`, 2-channel, `s16le` raw PCM |
