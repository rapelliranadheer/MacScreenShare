# Wire Protocol Specification

MacScreenShare exposes **two local LAN servers** (no cloud, no external STUN/TURN):
- **Port `8081` (Primary — Native Windows Viewer):** Single `TCP_NODELAY` socket with a 13-byte binary header.
- **Port `8080` (Fallback — Browser Viewer):** HTTP static files + `POST /api/pair` + `/ws` signaling for local WebRTC (`iceServers = []`).

---

## 1. Native Binary Protocol (Port `8081`)

### Discovery
- **Bonjour / mDNS Service:** `_macscreenshare._tcp.local.`
- **TXT Records:** `port=8081`, `web=8080`

### Packet Header (13 bytes, Big-Endian)
```text
Offset  Size  Field         Description
------  ----  ------------  -------------------------------------------
0       1     msgType       Message type byte (table below)
1       4     payloadLen    uint32 BE — byte length of payload
5       8     timestampUs   uint64 BE — monotonic microseconds timestamp
13      N     payload       Raw payload bytes
```

### Message Types

| Byte | Name | Direction | Payload |
| :--- | :--- | :--- | :--- |
| `0x01` | `AUTH_REQ` | Win → Mac | JSON `{ "pin": "123456" }` (rate-limited: 5 failures / 30 s) |
| `0x02` | `AUTH_OK` | Mac → Win | JSON stream config (see below) |
| `0x03` | `AUTH_ERR` | Mac → Win | JSON `{ "error": "..." }` (Mac closes socket) |
| `0x10` | `VIDEO_KEYFRAME` | Mac → Win | Raw **Annex-B** IDR frame with VPS/SPS/PPS (HEVC) or SPS/PPS (H.264) |
| `0x11` | `VIDEO_FRAME` | Mac → Win | Raw **Annex-B** P-frame (`AllowFrameReordering = false`, zero B-frames) |
| `0x20` | `INPUT_JSON` | Win → Mac | JSON input event (schema below) |
| `0x30` | `CONFIG_UPDATE` | Mac → Win | JSON config update when user changes settings live |
| `0x40` | `PING` | Win → Mac | Empty payload; echoes `timestampUs` in `PONG` |
| `0x41` | `PONG` | Mac → Win | Empty payload; client calculates LAN RTT |
| `0x50` | `CLIPBOARD_TEXT` | Both | UTF-8 plain text (max `256 KB`, loop-safe) |
| `0x60` | `AUDIO_PCM` | Mac → Win | Interleaved `48000 Hz`, stereo, `16-bit LE` signed PCM (opt-in) |

### `AUTH_OK` / `CONFIG_UPDATE` JSON
```json
{
  "codec": "hevc",
  "width": 1920,
  "height": 1080,
  "logicalWidth": 1536,
  "logicalHeight": 864,
  "fps": 120,
  "bitrateMbps": 50,
  "localCursor": false,
  "clipboardSync": true,
  "audio": false,
  "audioSampleRate": 48000,
  "audioChannels": 2,
  "audioFormat": "s16le"
}
```
> Only reinitialize the video decoder when `codec`, `width`, or `height` changes.

### `INPUT_JSON` (`0x20`) Events
Coordinates are normalized `[0.0 .. 1.0]` against the rendered video content rect (safe across DPI scaling and letterboxing):

```json
{ "t": "mm", "x": 0.512, "y": 0.334 }
{ "t": "md", "b": 0, "x": 0.512, "y": 0.334 }
{ "t": "mu", "b": 0, "x": 0.512, "y": 0.334 }
{ "t": "wh", "dx": 0, "dy": -120 }
{ "t": "kd", "code": "KeyC", "mods": { "ctrl": true, "shift": false, "alt": false, "meta": false } }
{ "t": "ku", "code": "KeyC", "mods": { "ctrl": true, "shift": false, "alt": false, "meta": false } }
{ "t": "ctrl", "action": "request_keyframe" }
{ "t": "ctrl", "action": "release_all" }
```

- **Buttons (`b`):** `0` = left, `1` = middle, `2` = right.
- **Key codes (`code`):** DOM `KeyboardEvent.code` strings (e.g., `"KeyC"`, `"Space"`, `"Enter"`, `"ArrowLeft"`, `"ShiftLeft"`).
- **Focus loss:** Send `{ "t": "ctrl", "action": "release_all" }` so no mouse button or modifier gets stuck.

---

## 2. Browser WebRTC Fallback (Port `8080`)
1. `GET /` serves `index.html`, `style.css`, and `app.js`.
2. `POST /api/pair` with `{ "pin": "123456" }` returns `{ "token": "<hex>" }` (rate-limited).
3. `GET /ws?token=<hex>` upgrades to WebSocket for SDP offer/answer & ICE candidate exchange.
4. Video streams over an H.264-preferred WebRTC track (`iceServers = []`).
5. Input uses two DataChannels:
   - `"input"` (reliable, ordered) — clicks, drags, `Space`-pan, keyboard, control events
   - `"mouse"` (unordered, `maxRetransmits = 0`) — hover mouse moves & coalesced wheel events
