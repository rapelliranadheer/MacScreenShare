# Mac Host Performance & Latency Spec (Handoff from Windows Viewer)

> **Purpose:** Verified findings from the native Windows 11 viewer (`MacScreenViewer.exe`) and concrete diagnostics + fixes to run on the **Mac host** to eliminate FPS/Mbps drops, video-scrolling lag, and occasional click/drag delay. Drop this file into **Antigravity on your Mac** and run the Quick Start Prompt at the bottom.

---

## 1. Verified Windows Viewer Baseline

The native Windows viewer is built, running, and verified on real hardware with **no browser/WebRTC overhead**:

| Component | Verified Status on Windows 11 (`Build 26100`) |
| :--- | :--- |
| **Binary** | `MacScreenViewer.exe` (pure C++20 / Win32 / D3D11 / Media Foundation, zero external DLLs) |
| **Socket** | TCP `<mac-ip>:8081`, `TCP_NODELAY = 1`, `SO_RCVBUF = 4 MB` |
| **Display Path** | `AMD Radeon(TM) Graphics` (`1920×1080 @ 144 Hz`), `DXGI_SWAP_EFFECT_FLIP_DISCARD`, `SetMaximumFrameLatency(1)`, `ALLOW_TEARING`, Per-Monitor DPI V2 |
| **HEVC Decoder** | `HEVCVideoExtension [HW/Sync] +D3D11 +LowLat (ZeroCopy)` (`MF_LOW_LATENCY = TRUE`) |
| **H.264 Decoder** | `Microsoft H264 Video Decoder MFT [HW/Sync] +D3D11 +LowLat (ZeroCopy)` (`CODECAPI_AVLowLatencyMode = TRUE` + `MF_LOW_LATENCY = TRUE`) |
| **Input Sender** | Dedicated thread, `mm` (mouse move) and `wh` (wheel) coalesced, flushed immediately ahead of `md`/`mu`/`kd`/`ku` |

### Observed Real-World Symptoms
1. **FPS and Mbps rise and fall together** in **both H.264 and HEVC** modes:
   - Example during YouTube playback / cursor movement: **`100+ fps ↔ ~23–24+ Mbps`**
   - When `Mbps` dips, `fps` drops proportionally.
2. **HEVC and H.264 show roughly the same bitrate** during streaming video (neither is hitting the `50 Mbps` ceiling — both sit around `~20–25 Mbps` when running fast).
3. **Figma edits at a medium pace feel fine**, but **very fast drags**, **scrolling during video playback**, and **occasional clicks** feel delayed/laggy.
4. **Windows Wi-Fi Note:** Laptop uses **Realtek RTL8852AE WiFi 6 (`5 GHz`)**. *(Roaming Aggressiveness should be set to **Lowest**, **Preferred Band = 5 GHz**, and Power Saving **Off** to avoid periodic Windows background scan stalls.)*

---

## 2. What Those Observations Mean

1. **The Mac's `50 Mbps` cap is NOT saturating the encoder during normal YouTube motion** — both H.264 and HEVC settle around `~20–25 Mbps` when delivering 100+ fps.
2. **FPS dropping in lockstep with Mbps points to one of two bottlenecks on the Mac / Wi-Fi path:**
   - **Variable frame delivery from `ScreenCaptureKit` / `VideoToolbox`** (only emits frames when content changes, OR stalls/drops frames when encoder queue or send buffer backs up).
   - **TCP head-of-line blocking + send-buffer backpressure over Wi-Fi** on the single port `8081` socket — any Wi-Fi retransmission jitter drops effective TCP throughput **and** delays frames + input events together.
3. **Why HEVC and H.264 look ~identical in bitrate right now:**
   - With `AllowFrameReordering = false` (zero B-frames), `MaxFrameDelayCount = 0`, and `RealTime = true`, `VideoToolbox` prioritizes speed/latency over aggressive HEVC compression efficiency, so both codecs output similar ~20–25 Mbps on live 1080p video unless explicitly constrained with `DataRateLimits` / profile tuning.

---

## 3. Step 1 — Add Mac-Side Per-Second Diagnostics (Log or Menu Bar)

Before changing encoding parameters, log these **exact counters once per second** (to console/log file and/or compact menu bar line) while streaming a YouTube video, scrolling fast, and dragging in Figma:

- `capturedFps` — frames delivered by `ScreenCaptureKit` `SCStreamOutput`
- `encodedFps` — frames emitted by `VideoToolbox` compression callback
- `sentFps` — frames actually written to the TCP `8081` socket
- `droppedBackpressure` — frames skipped because the previous send hadn't completed (or queue hit cap)
- `actualMbps` vs `targetMbps` — bytes sent × 8 / sec
- `avgFrameKB` & `maxFrameKB` — catch huge IDR keyframe or burst spikes
- `maxSendGapMs` — largest gap between two `sent` frames in the last second (catches Wi-Fi/TCP stalls immediately!)
- `encodeMs` — average & p95 `VideoToolbox` encode time (`submit → callback`)
- `inputRxPerSec` & `inputApplyMs` — incoming `INPUT_JSON` events/sec and `CGEventPost` latency

### How to read those numbers:
- **`capturedFps` < 100** → `ScreenCaptureKit` source/capture cadence issue (e.g., 30/60 fps YouTube, display refresh, or `minimumFrameInterval`).
- **`encodedFps` < `capturedFps`** or **`encodeMs` > 6 ms** → `VideoToolbox` encoder bottleneck.
- **`sentFps` < `encodedFps`** or **`droppedBackpressure` > 0** or **`maxSendGapMs` > 25 ms** → **TCP / Wi-Fi backpressure** (the #1 cause of simultaneous FPS + Mbps dips and click lag!).
- **`inputApplyMs` spikes during drags** → `InputInjector.swift` contention on the main queue / `CGEvent` posting.

---

## 4. Step 2 — High-Impact Fixes on the Mac Host (Priority Order)

### P0 — Eliminate TCP Backpressure & Stalls During Video Bursts
1. **Audit socket write path on port `8081`:**
   - Ensure video sends **never block** the `VideoToolbox` callback or the `INPUT_JSON` receive loop.
   - Bound the pending send queue to **1–2 frames max** (drop stale queued frames cleanly — on TCP, keep GOP/P-frame validity by flushing to a fresh IDR when dropping P-frames, or avoid queuing beyond `1–2` frames).
   - Enable `TCP_NODELAY = 1`, `SO_NOSIGPIPE`, `interactiveVideo` QoS (`NET_SERVICE_TYPE_VI`), and tune `SO_SNDBUF` (avoid huge 4 MB send buffers that create **bufferbloat** — test `256 KB–512 KB` vs default so Wi-Fi stalls don't trap 100+ ms of stale frames inside the kernel!).
2. **Separate Input from Video (Biggest perceived-latency win):**
   - Put `INPUT_JSON` (`mm`, `md`, `mu`, `wh`, `kd`, `ku`) + `PING`/`PONG` on a **dedicated lightweight socket (e.g., port `8082`, `TCP_NODELAY`)**, OR keep port `8081` for video and `8082` for control/input.
   - *Even better long-term:* move video frames to **UDP** (paced packets + sequence numbers + client PLI keyframe request on loss) so a single Wi-Fi retransmit never freezes video **or** delays a click.

### P1 — Tune `ScreenCaptureKit` & `VideoToolbox` for Steady 1080p90 / 1080p120
1. **Peak Bitrate Smoothing (`kVTCompressionPropertyKey_DataRateLimits`):**
   - Set **both** `AverageBitRate` AND a tight `DataRateLimits` ceiling (e.g. `1.2–1.5×` average over 1 second) so fast scrolling / video scene cuts don't fire `60–100 Mbps` micro-bursts across Wi-Fi.
   - Test **`20 / 25 / 30 Mbps` constrained** vs **`50 Mbps` unconstrained** in **both H.264 and HEVC**.
2. **Keyframe Frequency & Size:**
   - Avoid sending periodic full IDRs too frequently over Wi-Fi unless requested (`request_keyframe`). Each IDR can be `3–10×` larger than a P-frame and triggers a visible TCP stall on Wi-Fi.
   - Ensure `kVTCompressionPropertyKey_ExpectedFrameRate` matches the selected target (`60 / 90 / 120`) and `kVTCompressionPropertyKey_PrioritizeEncodingSpeedOverQuality = true` (if supported).
3. **`ScreenCaptureKit` Config Check:**
   - Verify `minimumFrameInterval = CMTime(value: 1, timescale: fps)`, `queueDepth` = `2–3` (no deep buffer), and check whether `showsCursor` matches `localCursor`.
   - Test **90 fps vs 120 fps** on YouTube playback and fast Figma drags — a locked steady `90 fps` with `0` stalls often feels *dramatically* faster than spiky `50–120 fps`.
4. **Compare HEVC vs H.264 on Mac:**
   - Verify which encoder is truly hardware-accelerated with lowest `encodeMs` (`kVTVideoEncoderSpecification_EnableHardwareAcceleratedVideoEncoder` + `RequireHardwareAcceleratedVideoEncoder`) and check `avgFrameKB` for HEVC vs H.264 on the exact same YouTube clip at `25 Mbps`.

### P1 — Smooth Input Handling (`InputInjector.swift`)
1. **Run `InputInjector` on a dedicated high-priority serial queue** (not blocked by capture/encode callbacks or UI updates).
2. **Coalesce `mm` (mouse move) events** if more than 1 arrives before `CGEventPost` executes — always warp/drag to the latest coordinates so fast Figma drags never lag behind a backlog of stale moves.
3. **Check scroll wheel scaling (`wh`):** Windows sends `±120` per mechanical notch (and small continuous deltas on precision touchpads). Verify Mac maps `dx`/`dy` smoothly with `CGEvent(scrollWheelEvent2Source:units:.pixel)` (or `.line` for notches) so YouTube scrolling is instant and proportional.

### P2 — Test `localCursor: true` Mode
- The Windows viewer **already supports `localCursor`** from `AUTH_OK` / `CONFIG_UPDATE` (when `true`, Windows displays its native 144 Hz hardware cursor instead of hiding it).
- Toggle `localCursor: true` on Mac (`showsCursor = false` in `ScreenCaptureKit`) and test Figma dragging — eliminates perceived cursor lag completely!

---

## 5. Quick Start Prompt for Antigravity on Mac

Copy this file (`MAC_HOST_OPTIMIZATION_SPEC.md`) to your Mac project folder and tell Antigravity:

> "Read `MAC_HOST_OPTIMIZATION_SPEC.md`. Inspect our Mac host (`ScreenCaptureKit` capture, `VideoToolbox` HEVC/H.264 encoder, TCP `8081` server, and `InputInjector.swift`). First add the per-second diagnostics (`capturedFps`, `encodedFps`, `sentFps`, `droppedBackpressure`, `actualMbps`, `avgFrameKB`/`maxFrameKB`, `maxSendGapMs`, `encodeMs`, `inputRxPerSec`/`inputApplyMs`). Then check `SO_SNDBUF`, send-queue blocking/backpressure, `DataRateLimits`, IDR frequency, and `InputInjector` queuing, and tell me the exact bottlenecks you find before making any breaking protocol changes."
