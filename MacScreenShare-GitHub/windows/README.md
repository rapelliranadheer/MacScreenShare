# Windows Native Viewer (`MacScreenViewer`)

This folder holds the **native Windows 11 viewer** that connects directly to the Mac host's low-latency port `8081` stream (zero browser/WebRTC overhead).

## How It Works
- **Networking:** Winsock2 TCP (`TCP_NODELAY = 1`) on port `8081` + Bonjour discovery (`_macscreenshare._tcp.local.` via `windns.h`).
- **Hardware Decode:** Windows Media Foundation MFT (`HEVC` / `H.264`, `MF_LOW_LATENCY = TRUE`, `CODECAPI_AVLowLatencyMode = TRUE`).
- **Rendering:** Direct3D 11 / DXGI (`DXGI_SWAP_EFFECT_FLIP_DISCARD`, `SetMaximumFrameLatency(1)`, Per-Monitor DPI Awareness V2).
- **Audio (Optional):** WASAPI shared-mode playback for `48 kHz`, stereo, `s16le` PCM (`0x60`).
- **Clipboard Sync:** Two-way UTF-8 plain text sync (`0x50`).

See [`../docs/PROTOCOL.md`](../docs/PROTOCOL.md) for the exact wire protocol specification.

## Adding the Windows Source Files Here
Copy **only source and build files** from your Windows workspace into this `windows/` folder — do **not** commit compiled binaries (`*.exe`, `*.obj`, `*.pdb`, `build/`, `bin/`, `obj/`, `.vs/`):

- Source files (`*.cpp`, `*.h`, `*.hlsl`, `*.rc`, or `*.cs` / `*.csproj`)
- Build script (`CMakeLists.txt` or `build.bat` / `*.sln`)
- Short usage/build instructions in this README

Upload compiled **`MacScreenViewer.exe`** builds under **GitHub → Releases** instead so users can download and run them directly!

## Don't Want to Build the Windows Viewer?
Use the **zero-install browser fallback** — open **Chrome** or **Edge** on Windows and navigate to `http://<mac-ip>:8080`, enter the 6-digit PIN from the Mac menu bar, and click **Fullscreen**.
