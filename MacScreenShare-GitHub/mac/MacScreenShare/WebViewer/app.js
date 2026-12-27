(() => {
  const pairScreen = document.getElementById("pair-screen");
  const pairForm = document.getElementById("pair-form");
  const pinInput = document.getElementById("pin-input");
  const connectBtn = document.getElementById("connect-btn");
  const pairError = document.getElementById("pair-error");

  const viewerScreen = document.getElementById("viewer-screen");
  const video = document.getElementById("remote-video");
  const hud = document.getElementById("hud");
  const statusBadge = document.getElementById("status-badge");
  const fullscreenBtn = document.getElementById("fullscreen-btn");
  const disconnectBtn = document.getElementById("disconnect-btn");

  let ws = null;
  let pc = null;
  let inputDc = null;
  let mouseDc = null;
  let hudTimer = null;
  let statsTimer = null;
  let lastBytes = 0;
  let lastStatsTs = 0;
  let localCursor = false;
  let pendingMove = null;
  let moveRafScheduled = false;
  let pendingScrollX = 0;
  let pendingScrollY = 0;
  let scrollRafScheduled = false;
  let lastHudWake = 0;
  const activeButtons = new Set();
  const activeKeys = new Set();

  function flushPendingMove(reliable = false) {
    if (!pendingMove) return;
    const msg = { t: "mm", x: pendingMove.x, y: pendingMove.y };
    pendingMove = null;
    if (reliable) {
      sendReliable(msg);
    } else {
      sendFast(msg);
    }
  }

  function showPairError(msg) {
    pairError.textContent = msg;
    pairError.classList.remove("hidden");
  }

  function clearPairError() {
    pairError.textContent = "";
    pairError.classList.add("hidden");
  }

  function setStatus(text) {
    statusBadge.textContent = text;
  }

  function applyCursorMode() {
    // Local cursor mode draws Windows' native 0 ms hardware cursor while Mac hides its captured cursor.
    video.style.cursor = localCursor ? "default" : "none";
  }

  function scheduleHudDim() {
    hud.classList.remove("dim");
    clearTimeout(hudTimer);
    hudTimer = setTimeout(() => {
      if (document.fullscreenElement) {
        hud.classList.add("dim");
      }
    }, 2500);
  }

  function startStatsPolling() {
    stopStatsPolling();
    lastBytes = 0;
    lastStatsTs = 0;
    statsTimer = setInterval(async () => {
      if (!pc || pc.connectionState !== "connected") return;
      try {
        const stats = await pc.getStats();
        let inbound = null;
        let codecName = "";
        stats.forEach((report) => {
          if (report.type === "inbound-rtp" && report.kind === "video") {
            inbound = report;
          }
        });
        if (!inbound) return;
        if (inbound.codecId) {
          const codec = stats.get(inbound.codecId);
          if (codec && codec.mimeType) {
            codecName = codec.mimeType.split("/")[1] || "";
          }
        }
        const now = inbound.timestamp || performance.now();
        const bytes = inbound.bytesReceived || 0;
        let mbps = 0;
        if (lastStatsTs > 0 && now > lastStatsTs) {
          mbps = ((bytes - lastBytes) * 8) / ((now - lastStatsTs) * 1000);
        }
        lastBytes = bytes;
        lastStatsTs = now;

        const w = inbound.frameWidth || video.videoWidth || 0;
        const h = inbound.frameHeight || video.videoHeight || 0;
        const fps = Math.round(inbound.framesPerSecond || 0);
        const jbMs = inbound.jitterBufferDelay && inbound.jitterBufferEmittedCount
          ? Math.round((inbound.jitterBufferDelay / inbound.jitterBufferEmittedCount) * 1000)
          : null;

        const parts = [`${w}×${h}`, `${fps} fps`];
        if (mbps > 0.1) parts.push(`${mbps.toFixed(1)} Mbps`);
        if (codecName) parts.push(codecName);
        if (jbMs !== null) parts.push(`JB ${jbMs}ms`);
        setStatus(parts.join(" · "));
      } catch {
        // Ignore transient getStats errors
      }
    }, 1000);
  }

  function stopStatsPolling() {
    if (statsTimer) {
      clearInterval(statsTimer);
      statsTimer = null;
    }
  }

  function cleanupSession(returnToPair = false, message = "") {
    stopStatsPolling();
    if (mouseDc) {
      mouseDc.close();
      mouseDc = null;
    }
    if (inputDc) {
      inputDc.close();
      inputDc = null;
    }
    if (pc) {
      pc.close();
      pc = null;
    }
    if (ws) {
      ws.close();
      ws = null;
    }
    video.srcObject = null;

    if (returnToPair) {
      viewerScreen.classList.add("hidden");
      pairScreen.classList.remove("hidden");
      connectBtn.disabled = false;
      if (message) showPairError(message);
      pinInput.focus();
    }
  }

  function sendReliable(obj) {
    if (inputDc && inputDc.readyState === "open") {
      inputDc.send(JSON.stringify(obj));
    }
  }

  function sendFast(obj) {
    const payload = JSON.stringify(obj);
    if (mouseDc && mouseDc.readyState === "open") {
      mouseDc.send(payload);
    } else if (inputDc && inputDc.readyState === "open") {
      inputDc.send(payload);
    }
  }

  // Computes normalized [0..1] coordinates relative to the actual rendered video content rect,
  // accounting for object-fit: contain letterboxing and Windows DPI scaling.
  function getNormalizedCoords(clientX, clientY) {
    const rect = video.getBoundingClientRect();
    if (rect.width <= 0 || rect.height <= 0) return null;

    const vw = video.videoWidth || 1920;
    const vh = video.videoHeight || 1080;
    const videoAspect = vw / vh;
    const elemAspect = rect.width / rect.height;

    let renderW = rect.width;
    let renderH = rect.height;
    let offsetX = 0;
    let offsetY = 0;

    if (elemAspect > videoAspect) {
      renderW = rect.height * videoAspect;
      offsetX = (rect.width - renderW) / 2;
    } else {
      renderH = rect.width / videoAspect;
      offsetY = (rect.height - renderH) / 2;
    }

    const x = (clientX - rect.left - offsetX) / renderW;
    const y = (clientY - rect.top - offsetY) / renderH;
    return {
      x: Math.min(1, Math.max(0, x)),
      y: Math.min(1, Math.max(0, y)),
    };
  }

  function setupPeerConnection() {
    pc = new RTCPeerConnection({ iceServers: [] });

    pc.ontrack = (event) => {
      // Minimize Chromium's WebRTC jitter buffer for near-instant local LAN video.
      if (event.receiver) {
        if ("playoutDelayHint" in event.receiver) {
          event.receiver.playoutDelayHint = 0;
        }
        if ("jitterBufferTarget" in event.receiver) {
          event.receiver.jitterBufferTarget = 0;
        }
      }

      if (event.streams && event.streams[0]) {
        video.srcObject = event.streams[0];
      } else {
        const stream = new MediaStream([event.track]);
        video.srcObject = stream;
      }
      video.play().catch(() => {});
    };

    pc.ondatachannel = (event) => {
      const ch = event.channel;
      if (ch.label === "mouse") {
        mouseDc = ch;
      } else {
        inputDc = ch;
        ch.onopen = () => {
          setStatus("Live");
          video.focus();
          startStatsPolling();
        };
        ch.onclose = () => {
          setStatus("Input closed");
        };
      }
    };

    pc.onicecandidate = (event) => {
      if (event.candidate && ws && ws.readyState === WebSocket.OPEN) {
        ws.send(JSON.stringify({
          type: "candidate",
          candidate: event.candidate.candidate,
          sdpMid: event.candidate.sdpMid,
          sdpMLineIndex: event.candidate.sdpMLineIndex,
        }));
      }
    };

    pc.onconnectionstatechange = () => {
      if (!pc) return;
      switch (pc.connectionState) {
        case "connected":
          startStatsPolling();
          break;
        case "connecting":
          setStatus("Connecting…");
          break;
        case "disconnected":
        case "failed":
        case "closed":
          stopStatsPolling();
          setStatus("Disconnected");
          break;
      }
    };
  }

  function connectWebSocket(token) {
    const scheme = location.protocol === "https:" ? "wss" : "ws";
    ws = new WebSocket(`${scheme}://${location.host}/ws?token=${encodeURIComponent(token)}`);

    ws.onopen = () => {
      setStatus("Negotiating…");
      setupPeerConnection();
    };

    ws.onmessage = async (event) => {
      let msg;
      try {
        msg = JSON.parse(event.data);
      } catch {
        return;
      }

      if (msg.type === "config") {
        if (typeof msg.localCursor === "boolean") {
          localCursor = msg.localCursor;
          applyCursorMode();
        }
      } else if (msg.type === "offer" && pc) {
        await pc.setRemoteDescription({ type: "offer", sdp: msg.sdp });
        const answer = await pc.createAnswer();
        await pc.setLocalDescription(answer);
        ws.send(JSON.stringify({ type: "answer", sdp: answer.sdp }));
      } else if (msg.type === "candidate" && pc) {
        try {
          await pc.addIceCandidate({
            candidate: msg.candidate,
            sdpMid: msg.sdpMid || null,
            sdpMLineIndex: msg.sdpMLineIndex ?? 0,
          });
        } catch {
          // Ignore late/invalid candidates
        }
      }
    };

    ws.onerror = () => {
      cleanupSession(true, "WebSocket connection failed.");
    };

    ws.onclose = () => {
      if (!viewerScreen.classList.contains("hidden")) {
        cleanupSession(true, "Disconnected from Mac host.");
      }
    };
  }

  pairForm.addEventListener("submit", async (e) => {
    e.preventDefault();
    clearPairError();
    const pin = pinInput.value.trim();
    if (!pin) return;

    connectBtn.disabled = true;
    try {
      const res = await fetch("/api/pair", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ pin }),
      });
      const data = await res.json().catch(() => ({}));
      if (!res.ok || !data.token) {
        showPairError(data.error || "Invalid PIN.");
        connectBtn.disabled = false;
        return;
      }

      pairScreen.classList.add("hidden");
      viewerScreen.classList.remove("hidden");
      applyCursorMode();
      setStatus("Connecting…");
      scheduleHudDim();
      connectWebSocket(data.token);
    } catch {
      showPairError("Cannot reach Mac host.");
      connectBtn.disabled = false;
    }
  });

  fullscreenBtn.addEventListener("click", async () => {
    try {
      if (document.fullscreenElement) {
        await document.exitFullscreen();
      } else {
        await viewerScreen.requestFullscreen();
        if (navigator.keyboard && navigator.keyboard.lock) {
          navigator.keyboard.lock(["Tab", "Escape"]).catch(() => {});
        }
      }
    } catch {
      // Fullscreen may be blocked by browser policy
    }
    video.focus();
    scheduleHudDim();
  });

  disconnectBtn.addEventListener("click", () => {
    cleanupSession(true);
  });

  document.addEventListener("fullscreenchange", () => {
    fullscreenBtn.textContent = document.fullscreenElement ? "Exit Fullscreen" : "Fullscreen";
    scheduleHudDim();
  });

  // Mouse & pointer input
  video.addEventListener("pointermove", (e) => {
    const now = performance.now();
    if (hud.classList.contains("dim") || now - lastHudWake > 400) {
      lastHudWake = now;
      scheduleHudDim();
    }
    const pt = getNormalizedCoords(e.clientX, e.clientY);
    if (!pt) return;
    pendingMove = pt;
    const isDragging = activeButtons.size > 0 || activeKeys.has("Space");
    if (!moveRafScheduled) {
      moveRafScheduled = true;
      requestAnimationFrame(() => {
        moveRafScheduled = false;
        // Keep drag / Spacebar-pan moves on the reliable ordered channel so they never race md/mu/kd.
        flushPendingMove(isDragging || activeButtons.size > 0 || activeKeys.has("Space"));
      });
    }
  });

  video.addEventListener("pointerdown", (e) => {
    video.focus();
    const pt = getNormalizedCoords(e.clientX, e.clientY);
    if (!pt) return;
    e.preventDefault();
    try { video.setPointerCapture(e.pointerId); } catch {}
    pendingMove = pt;
    flushPendingMove(true);
    activeButtons.add(e.button);
    sendReliable({ t: "md", b: e.button, x: pt.x, y: pt.y });
  });

  video.addEventListener("pointerup", (e) => {
    const pt = getNormalizedCoords(e.clientX, e.clientY);
    if (!pt) return;
    e.preventDefault();
    try { video.releasePointerCapture(e.pointerId); } catch {}
    pendingMove = pt;
    flushPendingMove(true);
    activeButtons.delete(e.button);
    sendReliable({ t: "mu", b: e.button, x: pt.x, y: pt.y });
  });

  video.addEventListener("pointercancel", (e) => {
    activeButtons.delete(e.button);
    sendReliable({ t: "ctrl", action: "release_all" });
  });

  video.addEventListener("contextmenu", (e) => {
    e.preventDefault();
  });

  video.addEventListener("wheel", (e) => {
    e.preventDefault();
    let dx = e.deltaX;
    let dy = e.deltaY;
    if (e.deltaMode === WheelEvent.DOM_DELTA_LINE) {
      dx *= 40;
      dy *= 40;
    } else if (e.deltaMode === WheelEvent.DOM_DELTA_PAGE) {
      dx *= window.innerWidth;
      dy *= window.innerHeight;
    }
    pendingScrollX += dx;
    pendingScrollY += dy;
    if (!scrollRafScheduled) {
      scrollRafScheduled = true;
      requestAnimationFrame(() => {
        scrollRafScheduled = false;
        if (pendingScrollX !== 0 || pendingScrollY !== 0) {
          sendFast({ t: "wh", dx: pendingScrollX, dy: pendingScrollY });
          pendingScrollX = 0;
          pendingScrollY = 0;
        }
      });
    }
  }, { passive: false });

  // Keyboard input (captured only while viewer is active)
  function isModifierCode(code) {
    return code.startsWith("Shift") || code.startsWith("Control") ||
           code.startsWith("Alt") || code.startsWith("Meta");
  }

  function sendKey(type, e) {
    if (viewerScreen.classList.contains("hidden")) return;
    e.preventDefault();
    e.stopPropagation();
    if (type === "kd" && e.repeat && isModifierCode(e.code)) return;
    flushPendingMove(true);
    if (type === "kd") activeKeys.add(e.code);
    if (type === "ku") activeKeys.delete(e.code);
    sendReliable({
      t: type,
      code: e.code,
      mods: {
        ctrl: e.ctrlKey,
        shift: e.shiftKey,
        alt: e.altKey,
        meta: e.metaKey,
      },
    });
  }

  window.addEventListener("keydown", (e) => {
    if (e.code === "F11") return;
    sendKey("kd", e);
  }, { capture: true });

  window.addEventListener("keyup", (e) => {
    if (e.code === "F11") return;
    sendKey("ku", e);
  }, { capture: true });

  // Prevent stuck mouse buttons or Space/modifiers when switching away from Chrome on Windows.
  window.addEventListener("blur", () => {
    if (viewerScreen.classList.contains("hidden")) return;
    if (activeButtons.size > 0 || activeKeys.size > 0) {
      activeButtons.clear();
      activeKeys.clear();
      sendReliable({ t: "ctrl", action: "release_all" });
    }
  });
})();
