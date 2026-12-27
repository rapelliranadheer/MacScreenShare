# Windows Viewer Phase 4 Update Prompt (Auto-Discovery, Clipboard & Audio)

> **Usage:** Copy everything below the line and paste it into Antigravity on your Windows laptop alongside your `MacScreenViewer.exe` project.
> **Important:** Do **NOT** change the existing video decoder, D3D11 present loop, or TCP `8081` framing — all Phase 4 additions are purely additive message types (`0x50` and `0x60`) so the current smooth performance stays completely untouched!

---

The Mac host now supports **Phase 4** daily-driver features using the exact same TCP port `8081` 13-byte big-endian binary header (`[1 byte msgType][4 bytes payloadLen BE][8 bytes timestampUs BE][payload]`):

### 1. Bonjour / mDNS Auto-Discovery (`_macscreenshare._tcp.local.`)
- The Mac host now advertises itself via mDNS/Bonjour:
  - **Service Type:** `_macscreenshare._tcp.local.`
  - **TXT Record:** `port=8081`, `web=8080`
- Add lightweight discovery in the connection dialog (using Windows built-in **`DnsStartBrowse`** from `windns.h` / `dnsapi.lib` — zero external deps!) so the user can pick the discovered Mac automatically even if the router changes its IP.
- Keep the manual IP:port text box as fallback (and remember the last successful host IP on disk).

### 2. Two-Way Text Clipboard Sync (`0x50 CLIPBOARD_TEXT`)
- **Payload:** Raw UTF-8 plain text bytes (max `256 KB`).
- **Mac → Windows (`0x50`):** When received, set the Windows clipboard (`OpenClipboard` → `EmptyClipboard` → `SetClipboardData(CF_UNICODETEXT, ...)`, converting UTF-8 → UTF-16). **Track the text you just set so you do NOT echo it back to Mac!**
- **Windows → Mac (`0x50`):** Listen for local clipboard changes (e.g., `AddClipboardFormatListener` / `WM_CLIPBOARDUPDATE`). When plain text (`CF_UNICODETEXT`) changes locally and differs from the last remote text, convert UTF-16 → UTF-8 and send a `0x50` packet (only if `<= 256 KB` and `clipboardSync == true` in `AUTH_OK`/`CONFIG_UPDATE`).
- Ignore `0x50` gracefully if clipboard sync is disabled.

### 3. Mac → Windows System Audio Playback (`0x60 AUDIO_PCM`)
- **Only sent when the user toggles "Forward Mac Audio to Windows" ON on the Mac.**
- **Format (exact, uncompressed, 0 ms codec latency):**
  - **Sample rate:** `48000 Hz`
  - **Channels:** `2` (stereo, interleaved)
  - **Sample format:** `16-bit signed little-endian PCM` (`s16le`)
  - Listed in `AUTH_OK` / `CONFIG_UPDATE` JSON as:
    ```json
    "audio": true, "audioSampleRate": 48000, "audioChannels": 2, "audioFormat": "s16le"
    ```
- **Windows playback (built-in WASAPI, zero external libraries):**
  - Initialize an `IAudioClient` shared-mode render stream (converting `s16le` → float32 if the mix format is float, or using `AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY`).
  - Push incoming `0x60` PCM chunks into a small lock-protected ring buffer (~`60–100 ms` max cap — if full, drop oldest samples so audio never drifts behind video!).
  - Do **NOT** block the video reader/decoder thread on audio playback — run audio feeding on its own lightweight thread or WASAPI event-driven render callback.

### 4. Keep `CONFIG_UPDATE` (`0x30`) Safe
- New fields in `AUTH_OK` / `CONFIG_UPDATE`: `clipboardSync` (bool), `audio` (bool), `audioSampleRate` (`48000`), `audioChannels` (`2`), `audioFormat` (`"s16le"`).
- **Do NOT reconnect or rebuild the video decoder** when only `clipboardSync`, `audio`, `localCursor`, `fps`, or `bitrateMbps` changes!
- Always skip unknown message types safely by reading and discarding `payloadLen` bytes.
