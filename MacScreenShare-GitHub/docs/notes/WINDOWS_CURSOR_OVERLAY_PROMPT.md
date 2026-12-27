# Windows Cursor Overlay Update Prompt (`0x21 CURSOR_POS`)

> **Usage:** Copy everything below the line and paste it into Antigravity on your Windows laptop alongside your `MacScreenViewer.exe` project.

---

The Mac host now supports a **backwards-compatible, dedicated ultra-low-latency Mac cursor overlay** (`msgType = 0x21`) so using a **Mac-attached wired mouse in Figma** feels instant on the 144 Hz Windows screen — without waiting for `VideoToolbox` encode or video decode!

Please update `MacScreenViewer.exe` cleanly with these exact protocol changes:

### 1. Opt In During `AUTH_REQ` (`0x01`)
Include `"cursorOverlay": true` in the JSON payload:
```json
{ "pin": "123456", "cursorOverlay": true }
```
- The Mac host sends `AUTH_OK` (`0x02`) and immediately follows with a `CONFIG_UPDATE` (`0x30`) containing:
  `"cursorOverlay": true | false` (and `"localCursor": true | false`).
- **Do NOT reconnect or rebuild the decoder** when only `cursorOverlay` or `localCursor` changes in `CONFIG_UPDATE`!
- When `cursorOverlay == true`, the Mac hides its baked-in cursor from the video stream (`showsCursor = false`) and sends `0x21 CURSOR_POS` packets at 120 Hz whenever the cursor moves, changes shape, or enters/leaves the virtual display.

### 2. Parse `0x21 CURSOR_POS` (10-Byte Payload, Big-Endian)
Packet uses the existing 13-byte header (`msgType = 0x21`, `payloadLen = 10`, `timestampUs`):
```text
byte 0:    visible (1 = inside Mac virtual display, 0 = on MacBook screen -> hide overlay)
byte 1:    shape   (0=arrow, 1=iBeam, 2=hand, 3=crosshair, 4=resizeEW, 5=resizeNS, 6=grab)
bytes 2-5: xNorm   (IEEE 754 float32, big-endian, 0.0 .. 1.0)
bytes 6-9: yNorm   (IEEE 754 float32, big-endian, 0.0 .. 1.0)
```

### 3. Render the Overlay Cursor Smoothly on Windows (144 Hz, Zero Flicker)
- Map `(xNorm, yNorm)` to the rendered video content rect in physical pixels (accounting for any letterboxing + Per-Monitor DPI V2).
- **Important:** Do **NOT** call `SetCursorPos()` for the overlay cursor (that would fight the Windows mouse/trackpad!).
- Instead, draw the crisp native cursor shape directly on top of the presented frame (either a **D3D11 overlay sprite/quad** drawn right after the NV12 video quad using the standard Windows cursor icons converted to textures with their real hotspots, **OR** a tiny topmost click-through layered child window `WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE` updating only on move).
  - **Shape mapping:**
    - `0` → `IDC_ARROW`
    - `1` → `IDC_IBEAM`
    - `2` → `IDC_HAND`
    - `3` → `IDC_CROSS`
    - `4` → `IDC_SIZEWE`
    - `5` → `IDC_SIZENS`
    - `6` → `IDC_SIZEALL` (or custom grab hand)
- **Trigger an immediate redraw/present** when `CURSOR_POS` updates (even if no new video frame arrived — remember when Figma is idle only the cursor moves!).
- When `visible == 0` (or when `cursorOverlay == false`), hide the overlay cursor cleanly.
- Ignore any unknown message types gracefully (skip `payloadLen` bytes).

### 4. Verify Compatibility
- Keep `localCursor == true` working as before (native Windows cursor visible, overlay hidden).
- When `cursorOverlay == true` and `localCursor == false`, hide Windows' own cursor over the video (`SetCursor(NULL)`) so only the crisp 144 Hz **Mac cursor overlay** shows (zero double cursor!).
