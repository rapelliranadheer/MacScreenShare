# Troubleshooting Guide

## 1. Screen Recording / Accessibility Keeps Showing "Request"
- **Wrong pane:** Make sure you enabled `MacScreenShare` in **both** `Privacy & Security → Screen & System Audio Recording` **and** `Privacy & Security → Accessibility`.
- **Restart required:** macOS does not apply **Screen Recording** until you **Quit & Reopen** `MacScreenShare`.
- **Rebuilt without a Team:** If `Team` is set to `None` (`Sign to Run Locally`), every Xcode rebuild changes the app hash and invalidates permissions. Select your free Apple ID under **Signing & Capabilities → Team** in Xcode, then remove the old stale entry (`−`) and re-add it once.

## 2. Windows Can't Connect (`<mac-ip>:8081` or `:8080`)
- Confirm both laptops are on the **same Wi-Fi network** (guest/hotel/corporate Wi-Fi often enables AP isolation, blocking laptop-to-laptop traffic).
- Click **Start Extended Display** on Mac first — the servers only listen while active.
- Check macOS **System Settings → Privacy & Security → Local Network** → allow **MacScreenShare**.
- Check Windows Firewall allows outbound connections for `MacScreenViewer.exe` / Chrome / Edge.

## 3. Windows Dragged Back From Second Screen Look Too Big on MacBook
- Switch Mac menu bar **Scale** to **`1536×864 HiDPI (Match Mac & Win 125%)`** (or **`1440×810 HiDPI`**).
- Your MacBook logical width (~`1512 px`) and Windows 125% logical size (`1536×864`) now match closely while still streaming crisp `1920×1080` video.

## 4. Mouse Cursor Feels Missing When Using a Mac-Attached Mouse
- Keep **`Zero-Lag Local Cursor (Windows)`** turned **OFF** in the Mac menu bar popup. That toggle hides the Mac cursor inside the video so Windows trackpad users get a local cursor.

## 5. Paused Video Shows `0 fps` in Stats
- Normal! `ScreenCaptureKit` only emits frames when pixels on the virtual display change, saving Wi-Fi bandwidth and battery when idle.

## 6. Periodic Wi-Fi Stutters / Ping Spikes
- Verify your Windows Wi-Fi adapter settings (**Device Manager → Network adapters → Properties**):
  - **Preferred Band:** `5 GHz`
  - **Roaming Aggressiveness:** `Lowest`
  - **Power Management:** uncheck *Allow the computer to turn off this device to save power*
- On Mac, temporarily turning off **AirDrop**, **Handoff**, and **Universal Control** can also reduce `awdl0` channel-hopping spikes.
- Plugging either laptop into the router via **Ethernet** eliminates the 5 GHz Wi-Fi double-hop entirely.
