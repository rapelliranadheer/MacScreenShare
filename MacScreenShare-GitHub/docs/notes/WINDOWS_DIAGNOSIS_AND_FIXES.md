# Windows Viewer Diagnosis & Fix Prompt (From Mac Host Logs)

> **Usage:** Copy everything below the line and paste it into Antigravity on your Windows laptop alongside your `MacScreenViewer.exe` project.

---

### Verified Mac-Side Measurements (Already Checked)
- **Mac → Router Wi-Fi (`<router-ip>`):** `20/20` packets, **`0%` loss, `min/avg/max = 2.3 / 3.0 / 4.6 ms`** (rock solid).
- **Mac capture & encoder:** `vtDrop = 0` everywhere; `cap = 104, enc = 103` (pipelines >100 fps fine). `InputInjector` averages **`0.16–0.28 ms`**.
- **HEVC vs H.264 (Mac logs):**
  - **HEVC** is **dramatically cleaner** (`bpDrop = 0` on almost every second; only tiny `1–6` drops, `avg = 1–19 KB`, `0.3–14.4 Mbps`).
  - **H.264** suffered repeated **450–550 ms TCP send stalls** (`pend = 6–7`, `bpDrop = 27–71`, `maxGap = 506–562 ms`) even at only **`6–14 Mbps`**.
- **Conclusion:** Because Mac→Router is `3.0 ms` max `4.6 ms` and bitrate is well under `30 Mbps`, the `450–550 ms` TCP stalls are caused by either:
  1. **Windows TCP `recv()` thread being blocked by synchronous Media Foundation decode/render** (closing the TCP receive window / filling `SO_RCVBUF`), **and/or**
  2. **Windows Realtek RTL8852AE Wi-Fi 6 stalls** (background scanning / power saving / roaming).

---

### Please Inspect & Fix These on Windows (`MacScreenViewer.exe`)

1. **CRITICAL — Decouple TCP `recv()` from Media Foundation decoding:**
   - Verify whether the socket reader loop runs synchronous MFT `ProcessInput`/`ProcessOutput` or D3D11 present on the **same thread**.
   - If so, split them immediately:
     - **Thread 1 (Network Reader, `THREAD_PRIORITY_HIGHEST`):** Only calls `recv()` + parses 13-byte headers + pushes complete Annex-B frames into a bounded queue (and handles `PONG`/`CONFIG_UPDATE`). It must **never** call Media Foundation or D3D11.
     - **Thread 2 (Decoder + Renderer):** Pulls frames from the queue, decodes via hardware MFT (`HEVC` preferred, `MF_LOW_LATENCY = TRUE`), and presents the **newest** decoded frame immediately (`FLIP_DISCARD`, `SetMaximumFrameLatency(1)`).
   - Log `maxRecvQueueDepth` so we know instantly if the decoder ever falls behind the socket!

2. **Add a quick Windows → Router ping test:**
   - Run `ping -n 30 <router-ip>` from PowerShell and report `min / avg / max ms` and any packet loss.
   - If max ping exceeds `~20 ms` (or spikes to `100–500 ms`), the culprit is the **Realtek RTL8852AE** Wi-Fi settings:
     - **Device Manager → Realtek RTL8852AE → Properties → Advanced:**
       - `Preferred Band` → **5 GHz**
       - `Roaming Aggressiveness` → **1. Lowest**
       - `Power Management` tab → uncheck **"Allow the computer to turn off this device to save power"**

3. **Do NOT spam `request_keyframe` (`0x20`):**
   - Remember every `request_keyframe` forces a huge `150–350 KB` IDR frame on an already-stalled TCP pipe, which caused `bpDrop=71` cascades on the Mac.
   - Only send `request_keyframe` on actual decoder errors, rate-limited to **max 1 per 2 seconds**.

4. **Fix `CONFIG_UPDATE` (`0x30`) for `localCursor`:**
   - Never reconnect or rebuild the decoder when only `localCursor`, `fps`, or `bitrateMbps` changes. Only rebuild the MFT if `codec`, `width`, or `height` changes.
   - Also keep `localCursor` working cleanly when toggled (show Windows cursor if `true`, hide with `SetCursor(NULL)` if `false`).

5. **Add per-second Windows diagnostics (console/log + toggleable overlay):**
   - Report every second: `rxFps`, `decFps`, `renderFps`, `maxRxGapMs`, `avgDecodeMs`/`p95DecodeMs`, `maxRecvQueueDepth`, `rxMbps`, `rttMs` (from `PING`/`PONG`), and `idrReqCount`.
   - Also log which GPU adapter (`AMD Radeon` vs `NVIDIA RTX 3050`) is doing the decode & present.

6. **Keep `HEVC` as the recommended test codec first** (and send back `ping` results + 5–10 lines of the new Windows per-second stats while playing YouTube + scrolling + dragging in Figma!).
