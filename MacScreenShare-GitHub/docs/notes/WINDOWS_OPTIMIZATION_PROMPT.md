# Windows Viewer Optimization Prompt (Drop Into Antigravity on Windows)

> **Usage:** Copy everything below the line and paste it into Antigravity on your Windows laptop alongside your `MacScreenViewer.exe` project.

---

Inspect `MacScreenViewer.exe` (C++20 / Win32 / D3D11 / Media Foundation) and apply these **non-breaking** low-latency & smoothness fixes (keeping the exact same TCP port `8081` 13-byte binary protocol):

1. **Fix `CONFIG_UPDATE` (`0x30`) handling — do NOT reconnect or reset decoder on `localCursor`-only changes:**
   - Currently toggling `localCursor` on the Mac can cause a reconnect / "connect redirect" feel or unnecessary decoder teardown.
   - Only reinitialize the Media Foundation decoder MFT when `codec`, `width`, or `height` actually changes.
   - If only `localCursor`, `fps`, or `bitrateMbps` changes, just update cursor visibility (`ShowCursor` / `WM_SETCURSOR`) and stats metadata without dropping the connection or flashing the screen.

2. **Add per-second Windows-side diagnostics (overlay + log):**
   - Print/show: `rxFps` (frames read from socket), `decFps` (frames output by MFT), `renderFps` (frames presented), `droppedOldFrames`, `rxMbps`, `avgDecodeMs` / `p95DecodeMs`, `maxRxGapMs`, `rttMs` (from `PING`/`PONG`), and `idrReqCount`.
   - This immediately separates Wi-Fi/Mac delivery gaps (`maxRxGapMs`) from Windows decode/present stalls (`decodeMs`).

3. **Zero-queue latest-frame rendering (never accumulate lag during bursts):**
   - Between the network reader, decoder output, and D3D11 present, never keep more than **1 pending decoded frame** waiting to render. If multiple frames decode during a brief Wi-Fi catch-up burst, present the **newest** frame immediately and discard stale ones.
   - Confirm `DXGI_SWAP_EFFECT_FLIP_DISCARD`, `SetMaximumFrameLatency(1)`, and `Present(0, DXGI_PRESENT_ALLOW_TEARING)` (when tearing supported) are active so the 144 Hz panel never waits on VSync.
   - Keep `SO_RCVBUF` reasonable (e.g. `1 MB` instead of `4 MB` so stale data doesn't linger in the kernel during hiccups) and verify `TCP_NODELAY = 1`.

4. **Check decoder drain behavior during `VIDEO_KEYFRAME` (`0x10`):**
   - When a `0x10` keyframe arrives after a Mac backpressure drop, make sure the MFT doesn't stall waiting for old reference frames — keep `MF_LOW_LATENCY = TRUE` and `CODECAPI_AVLowLatencyMode = TRUE`, and only send `request_keyframe` when a real decode error occurs (rate-limited to max 1/sec so it never triggers an IDR storm).

5. **Check Realtek RTL8852AE Wi-Fi 6 adapter settings (quick note for user):**
   - Verify **Preferred Band = 5 GHz**, **Roaming Aggressiveness = Lowest**, and **Power Management ("Allow computer to turn off this device") = OFF** in Device Manager. Periodic Windows background Wi-Fi scans cause classic 50–150 ms `maxRxGapMs` hangs!

6. **Keep `localCursor: true` working seamlessly when toggled on Mac:**
   - When `localCursor` is `true`, show the native Windows cursor immediately (`0 ms` lag).
   - When `localCursor` is `false`, hide the local Windows cursor over the video (`SetCursor(NULL)`) so the Mac's native cursor (including Figma I-beam/resize/hand icons) renders cleanly with no double cursor.

7. **Input thread priority & responsiveness:**
   - Run the `INPUT_JSON` sender on a dedicated high-priority thread (`THREAD_PRIORITY_ABOVE_NORMAL`).
   - Flush pending coalesced `mm` immediately before every `md`/`mu`/`kd`/`ku`, and coalesce `WM_MOUSEWHEEL` per tick so scrolling during YouTube playback never builds up lag.
   - Also send a `PING` (`0x40`) once per second to keep RTT stats live.

After applying these, test **both** `H.264` and `HEVC` at `90 fps` and `120 fps` (`25–35 Mbps`) while playing YouTube + fast scrolling + dragging in Figma, and report 5–10 lines of the new per-second stats.Inspect `MacScreenViewer.exe` (C++20 / Win32 / D3D11 / Media Foundation) and apply these **non-breaking** low-latency & smoothness fixes (keeping the exact same TCP port `8081` 13-byte binary protocol):

1. **Fix `CONFIG_UPDATE` (`0x30`) handling — do NOT reconnect or reset decoder on `localCursor`-only changes:**
   - Currently toggling `localCursor` on the Mac can cause a reconnect / "connect redirect" feel or unnecessary decoder teardown.
   - Only reinitialize the Media Foundation decoder MFT when `codec`, `width`, or `height` actually changes.
   - If only `localCursor`, `fps`, or `bitrateMbps` changes, just update cursor visibility (`ShowCursor` / `WM_SETCURSOR`) and stats metadata without dropping the connection or flashing the screen.

2. **Add per-second Windows-side diagnostics (overlay + log):**
   - Print/show: `rxFps` (frames read from socket), `decFps` (frames output by MFT), `renderFps` (frames presented), `droppedOldFrames`, `rxMbps`, `avgDecodeMs` / `p95DecodeMs`, `maxRxGapMs`, `rttMs` (from `PING`/`PONG`), and `idrReqCount`.
   - This immediately separates Wi-Fi/Mac delivery gaps (`maxRxGapMs`) from Windows decode/present stalls (`decodeMs`).

3. **Zero-queue latest-frame rendering (never accumulate lag during bursts):**
   - Between the network reader, decoder output, and D3D11 present, never keep more than **1 pending decoded frame** waiting to render. If multiple frames decode during a brief Wi-Fi catch-up burst, present the **newest** frame immediately and discard stale ones.
   - Confirm `DXGI_SWAP_EFFECT_FLIP_DISCARD`, `SetMaximumFrameLatency(1)`, and `Present(0, DXGI_PRESENT_ALLOW_TEARING)` (when tearing supported) are active so the 144 Hz panel never waits on VSync.
   - Keep `SO_RCVBUF` reasonable (e.g. `1 MB` instead of `4 MB` so stale data doesn't linger in the kernel during hiccups) and verify `TCP_NODELAY = 1`.

4. **Check decoder drain behavior during `VIDEO_KEYFRAME` (`0x10`):**
   - When a `0x10` keyframe arrives after a Mac backpressure drop, make sure the MFT doesn't stall waiting for old reference frames — keep `MF_LOW_LATENCY = TRUE` and `CODECAPI_AVLowLatencyMode = TRUE`, and only send `request_keyframe` when a real decode error occurs (rate-limited to max 1/sec so it never triggers an IDR storm).

5. **Check Realtek RTL8852AE Wi-Fi 6 adapter settings (quick note for user):**
   - Verify **Preferred Band = 5 GHz**, **Roaming Aggressiveness = Lowest**, and **Power Management ("Allow computer to turn off this device") = OFF** in Device Manager. Periodic Windows background Wi-Fi scans cause classic 50–150 ms `maxRxGapMs` hangs!

6. **Keep `localCursor: true` working seamlessly when toggled on Mac:**
   - When `localCursor` is `true`, show the native Windows cursor immediately (`0 ms` lag).
   - When `localCursor` is `false`, hide the local Windows cursor over the video (`SetCursor(NULL)`) so the Mac's native cursor (including Figma I-beam/resize/hand icons) renders cleanly with no double cursor.

7. **Input thread priority & responsiveness:**
   - Run the `INPUT_JSON` sender on a dedicated high-priority thread (`THREAD_PRIORITY_ABOVE_NORMAL`).
   - Flush pending coalesced `mm` immediately before every `md`/`mu`/`kd`/`ku`, and coalesce `WM_MOUSEWHEEL` per tick so scrolling during YouTube playback never builds up lag.
   - Also send a `PING` (`0x40`) once per second to keep RTT stats live.

After applying these, test **both** `H.264` and `HEVC` at `90 fps` and `120 fps` (`25–35 Mbps`) while playing YouTube + fast scrolling + dragging in Figma, and report 5–10 lines of the new per-second stats.Inspect `MacScreenViewer.exe` (C++20 / Win32 / D3D11 / Media Foundation) and apply these **non-breaking** low-latency & smoothness fixes (keeping the exact same TCP port `8081` 13-byte binary protocol):

1. **Fix `CONFIG_UPDATE` (`0x30`) handling — do NOT reconnect or reset decoder on `localCursor`-only changes:**
   - Currently toggling `localCursor` on the Mac can cause a reconnect / "connect redirect" feel or unnecessary decoder teardown.
   - Only reinitialize the Media Foundation decoder MFT when `codec`, `width`, or `height` actually changes.
   - If only `localCursor`, `fps`, or `bitrateMbps` changes, just update cursor visibility (`ShowCursor` / `WM_SETCURSOR`) and stats metadata without dropping the connection or flashing the screen.

2. **Add per-second Windows-side diagnostics (overlay + log):**
   - Print/show: `rxFps` (frames read from socket), `decFps` (frames output by MFT), `renderFps` (frames presented), `droppedOldFrames`, `rxMbps`, `avgDecodeMs` / `p95DecodeMs`, `maxRxGapMs`, `rttMs` (from `PING`/`PONG`), and `idrReqCount`.
   - This immediately separates Wi-Fi/Mac delivery gaps (`maxRxGapMs`) from Windows decode/present stalls (`decodeMs`).

3. **Zero-queue latest-frame rendering (never accumulate lag during bursts):**
   - Between the network reader, decoder output, and D3D11 present, never keep more than **1 pending decoded frame** waiting to render. If multiple frames decode during a brief Wi-Fi catch-up burst, present the **newest** frame immediately and discard stale ones.
   - Confirm `DXGI_SWAP_EFFECT_FLIP_DISCARD`, `SetMaximumFrameLatency(1)`, and `Present(0, DXGI_PRESENT_ALLOW_TEARING)` (when tearing supported) are active so the 144 Hz panel never waits on VSync.
   - Keep `SO_RCVBUF` reasonable (e.g. `1 MB` instead of `4 MB` so stale data doesn't linger in the kernel during hiccups) and verify `TCP_NODELAY = 1`.

4. **Check decoder drain behavior during `VIDEO_KEYFRAME` (`0x10`):**
   - When a `0x10` keyframe arrives after a Mac backpressure drop, make sure the MFT doesn't stall waiting for old reference frames — keep `MF_LOW_LATENCY = TRUE` and `CODECAPI_AVLowLatencyMode = TRUE`, and only send `request_keyframe` when a real decode error occurs (rate-limited to max 1/sec so it never triggers an IDR storm).

5. **Check Realtek RTL8852AE Wi-Fi 6 adapter settings (quick note for user):**
   - Verify **Preferred Band = 5 GHz**, **Roaming Aggressiveness = Lowest**, and **Power Management ("Allow computer to turn off this device") = OFF** in Device Manager. Periodic Windows background Wi-Fi scans cause classic 50–150 ms `maxRxGapMs` hangs!

6. **Keep `localCursor: true` working seamlessly when toggled on Mac:**
   - When `localCursor` is `true`, show the native Windows cursor immediately (`0 ms` lag).
   - When `localCursor` is `false`, hide the local Windows cursor over the video (`SetCursor(NULL)`) so the Mac's native cursor (including Figma I-beam/resize/hand icons) renders cleanly with no double cursor.

7. **Input thread priority & responsiveness:**
   - Run the `INPUT_JSON` sender on a dedicated high-priority thread (`THREAD_PRIORITY_ABOVE_NORMAL`).
   - Flush pending coalesced `mm` immediately before every `md`/`mu`/`kd`/`ku`, and coalesce `WM_MOUSEWHEEL` per tick so scrolling during YouTube playback never builds up lag.
   - Also send a `PING` (`0x40`) once per second to keep RTT stats live.

After applying these, test **both** `H.264` and `HEVC` at `90 fps` and `120 fps` (`25–35 Mbps`) while playing YouTube + fast scrolling + dragging in Figma, and report 5–10 lines of the new per-second stats.Inspect `MacScreenViewer.exe` (C++20 / Win32 / D3D11 / Media Foundation) and apply these **non-breaking** low-latency & smoothness fixes (keeping the exact same TCP port `8081` 13-byte binary protocol):

1. **Fix `CONFIG_UPDATE` (`0x30`) handling — do NOT reconnect or reset decoder on `localCursor`-only changes:**
   - Currently toggling `localCursor` on the Mac can cause a reconnect / "connect redirect" feel or unnecessary decoder teardown.
   - Only reinitialize the Media Foundation decoder MFT when `codec`, `width`, or `height` actually changes.
   - If only `localCursor`, `fps`, or `bitrateMbps` changes, just update cursor visibility (`ShowCursor` / `WM_SETCURSOR`) and stats metadata without dropping the connection or flashing the screen.

2. **Add per-second Windows-side diagnostics (overlay + log):**
   - Print/show: `rxFps` (frames read from socket), `decFps` (frames output by MFT), `renderFps` (frames presented), `droppedOldFrames`, `rxMbps`, `avgDecodeMs` / `p95DecodeMs`, `maxRxGapMs`, `rttMs` (from `PING`/`PONG`), and `idrReqCount`.
   - This immediately separates Wi-Fi/Mac delivery gaps (`maxRxGapMs`) from Windows decode/present stalls (`decodeMs`).

3. **Zero-queue latest-frame rendering (never accumulate lag during bursts):**
   - Between the network reader, decoder output, and D3D11 present, never keep more than **1 pending decoded frame** waiting to render. If multiple frames decode during a brief Wi-Fi catch-up burst, present the **newest** frame immediately and discard stale ones.
   - Confirm `DXGI_SWAP_EFFECT_FLIP_DISCARD`, `SetMaximumFrameLatency(1)`, and `Present(0, DXGI_PRESENT_ALLOW_TEARING)` (when tearing supported) are active so the 144 Hz panel never waits on VSync.
   - Keep `SO_RCVBUF` reasonable (e.g. `1 MB` instead of `4 MB` so stale data doesn't linger in the kernel during hiccups) and verify `TCP_NODELAY = 1`.

4. **Check decoder drain behavior during `VIDEO_KEYFRAME` (`0x10`):**
   - When a `0x10` keyframe arrives after a Mac backpressure drop, make sure the MFT doesn't stall waiting for old reference frames — keep `MF_LOW_LATENCY = TRUE` and `CODECAPI_AVLowLatencyMode = TRUE`, and only send `request_keyframe` when a real decode error occurs (rate-limited to max 1/sec so it never triggers an IDR storm).

5. **Check Realtek RTL8852AE Wi-Fi 6 adapter settings (quick note for user):**
   - Verify **Preferred Band = 5 GHz**, **Roaming Aggressiveness = Lowest**, and **Power Management ("Allow computer to turn off this device") = OFF** in Device Manager. Periodic Windows background Wi-Fi scans cause classic 50–150 ms `maxRxGapMs` hangs!

6. **Keep `localCursor: true` working seamlessly when toggled on Mac:**
   - When `localCursor` is `true`, show the native Windows cursor immediately (`0 ms` lag).
   - When `localCursor` is `false`, hide the local Windows cursor over the video (`SetCursor(NULL)`) so the Mac's native cursor (including Figma I-beam/resize/hand icons) renders cleanly with no double cursor.

7. **Input thread priority & responsiveness:**
   - Run the `INPUT_JSON` sender on a dedicated high-priority thread (`THREAD_PRIORITY_ABOVE_NORMAL`).
   - Flush pending coalesced `mm` immediately before every `md`/`mu`/`kd`/`ku`, and coalesce `WM_MOUSEWHEEL` per tick so scrolling during YouTube playback never builds up lag.
   - Also send a `PING` (`0x40`) once per second to keep RTT stats live.

After applying these, test **both** `H.264` and `HEVC` at `90 fps` and `120 fps` (`25–35 Mbps`) while playing YouTube + fast scrolling + dragging in Figma, and report 5–10 lines of the new per-second stats.
