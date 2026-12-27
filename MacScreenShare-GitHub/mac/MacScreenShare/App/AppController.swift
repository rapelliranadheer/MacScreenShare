import Foundation
import AppKit
import Combine
import ServiceManagement
import WebRTC

@MainActor
final class AppController: ObservableObject {
    private enum PrefKey {
        static let displayPreset = "displayPreset"
        static let targetFPS = "targetFPS"
        static let bitrateMbps = "bitrateMbps"
        static let codec = "codec"
        static let localCursor = "localCursor"
        static let mapCtrlToCmd = "mapCtrlToCmd"
        static let mapAltToOption = "mapAltToOption"
        static let clipboardSync = "clipboardSyncEnabled"
        static let audioForwarding = "audioForwardingEnabled"
    }

    @Published private(set) var isRunning = false
    @Published private(set) var statusText = "Stopped"
    @Published private(set) var viewerConnected = false
    @Published private(set) var nativeConnected = false
    @Published private(set) var pin = AppController.generatePIN()
    @Published private(set) var localURL = "http://localhost:8080"
    @Published private(set) var nativeAddress = "localhost:8081"
    @Published private(set) var lastError: String?
    @Published private(set) var hasScreenPermission = false
    @Published private(set) var hasAccessibilityPermission = false
    @Published var launchAtLogin = false

    @Published var mapCtrlToCmd: Bool {
        didSet {
            UserDefaults.standard.set(mapCtrlToCmd, forKey: PrefKey.mapCtrlToCmd)
            inputInjector.mapCtrlToCmd = mapCtrlToCmd
        }
    }
    @Published var mapAltToOption: Bool {
        didSet {
            UserDefaults.standard.set(mapAltToOption, forKey: PrefKey.mapAltToOption)
            inputInjector.mapAltToOption = mapAltToOption
        }
    }

    // Phase 2, 3 & 4 persisted tuning controls
    @Published var displayPreset: DisplayPreset {
        didSet {
            UserDefaults.standard.set(displayPreset.rawValue, forKey: PrefKey.displayPreset)
            if oldValue != displayPreset && isRunning {
                Task { await restartCaptureAndDisplay() }
            }
        }
    }
    @Published var targetFPS: Int {
        didSet {
            UserDefaults.standard.set(targetFPS, forKey: PrefKey.targetFPS)
            webRTC.updateParameters(maxBitrateBps: bitrateMbps * 1_000_000, maxFramerate: targetFPS, qualityMode: qualityMode)
            if oldValue != targetFPS && isRunning {
                Task { await restartCaptureAndDisplay() }
            }
        }
    }
    @Published var bitrateMbps: Int {
        didSet {
            UserDefaults.standard.set(bitrateMbps, forKey: PrefKey.bitrateMbps)
            webRTC.updateParameters(maxBitrateBps: bitrateMbps * 1_000_000, maxFramerate: targetFPS, qualityMode: qualityMode)
            if oldValue != bitrateMbps && isRunning && nativeConnected {
                configureNativeEncoder()
                sendNativeConfig()
            }
        }
    }
    @Published var codec: VideoCodec {
        didSet {
            UserDefaults.standard.set(codec.rawValue, forKey: PrefKey.codec)
            if oldValue != codec && isRunning && nativeConnected {
                configureNativeEncoder()
                sendNativeConfig()
            }
        }
    }
    @Published var qualityMode: StreamQualityMode = .smoothVideo {
        didSet {
            webRTC.updateParameters(maxBitrateBps: bitrateMbps * 1_000_000, maxFramerate: targetFPS, qualityMode: qualityMode)
        }
    }
    @Published var localCursor: Bool {
        didSet {
            UserDefaults.standard.set(localCursor, forKey: PrefKey.localCursor)
            if oldValue != localCursor {
                sendViewerConfig()
                sendNativeConfig()
                if isRunning {
                    Task { await restartCaptureOnly() }
                }
            }
        }
    }
    @Published var clipboardSyncEnabled: Bool {
        didSet {
            UserDefaults.standard.set(clipboardSyncEnabled, forKey: PrefKey.clipboardSync)
            if clipboardSyncEnabled && nativeConnected {
                clipboardSync.start()
            } else {
                clipboardSync.stop()
            }
            if oldValue != clipboardSyncEnabled {
                sendNativeConfig()
            }
        }
    }
    @Published var audioForwardingEnabled: Bool {
        didSet {
            UserDefaults.standard.set(audioForwardingEnabled, forKey: PrefKey.audioForwarding)
            if oldValue != audioForwardingEnabled {
                sendNativeConfig()
                if isRunning {
                    Task { await restartCaptureOnly() }
                }
            }
        }
    }

    private let httpPort: UInt16 = 8080
    private let nativePort: UInt16 = 8081

    private let displayManager = VirtualDisplayManager()
    private let captureManager = ScreenCaptureManager()
    private let server = LocalServer()
    private let webRTC = WebRTCManager()
    private let nativeServer = NativeStreamServer()
    private let vtEncoder = VideoToolboxEncoder()
    private let inputInjector = InputInjector()
    private let clipboardSync = ClipboardSyncManager()

    private var webRTCConnected = false

    init() {
        let d = UserDefaults.standard
        if let rawPreset = d.string(forKey: PrefKey.displayPreset), let p = DisplayPreset(rawValue: rawPreset) {
            self.displayPreset = p
        } else {
            self.displayPreset = .matched1536
        }
        let savedFPS = d.integer(forKey: PrefKey.targetFPS)
        self.targetFPS = [60, 90, 120].contains(savedFPS) ? savedFPS : 120
        let savedMbps = d.integer(forKey: PrefKey.bitrateMbps)
        self.bitrateMbps = [25, 35, 50, 65, 80].contains(savedMbps) ? savedMbps : 50
        if let rawCodec = d.string(forKey: PrefKey.codec), let c = VideoCodec(rawValue: rawCodec) {
            self.codec = c
        } else {
            self.codec = .hevc
        }
        self.localCursor = d.object(forKey: PrefKey.localCursor) != nil ? d.bool(forKey: PrefKey.localCursor) : false
        self.mapCtrlToCmd = d.object(forKey: PrefKey.mapCtrlToCmd) != nil ? d.bool(forKey: PrefKey.mapCtrlToCmd) : true
        self.mapAltToOption = d.object(forKey: PrefKey.mapAltToOption) != nil ? d.bool(forKey: PrefKey.mapAltToOption) : true
        self.clipboardSyncEnabled = d.object(forKey: PrefKey.clipboardSync) != nil ? d.bool(forKey: PrefKey.clipboardSync) : true
        self.audioForwardingEnabled = d.object(forKey: PrefKey.audioForwarding) != nil ? d.bool(forKey: PrefKey.audioForwarding) : false
        self.launchAtLogin = (SMAppService.mainApp.status == .enabled)

        setupCallbacks()
        refreshPermissions()
        updateLocalURL()
        print("[MacScreenShare] App path: \(Bundle.main.bundlePath)")
        print("[MacScreenShare] Native: \(nativeAddress)  Web: \(localURL)  PIN: \(pin)  Bonjour: _macscreenshare._tcp")
    }

    func setLaunchAtLogin(_ enabled: Bool) {
        do {
            if enabled {
                try SMAppService.mainApp.register()
            } else {
                try SMAppService.mainApp.unregister()
            }
            launchAtLogin = (SMAppService.mainApp.status == .enabled)
            lastError = nil
        } catch {
            launchAtLogin = (SMAppService.mainApp.status == .enabled)
            lastError = "Launch at Login: \(error.localizedDescription)"
        }
    }

    func refreshPermissions() {
        hasScreenPermission = CGPreflightScreenCaptureAccess()
        hasAccessibilityPermission = InputInjector.isAccessibilityTrusted(prompt: false)
        launchAtLogin = (SMAppService.mainApp.status == .enabled)
    }

    func requestScreenPermission() {
        _ = CGRequestScreenCaptureAccess()
        if let url = URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_ScreenCapture") {
            NSWorkspace.shared.open(url)
        }
        refreshPermissions()
    }

    func requestAccessibilityPermission() {
        _ = InputInjector.isAccessibilityTrusted(prompt: true)
        if let url = URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility") {
            NSWorkspace.shared.open(url)
        }
        refreshPermissions()
    }

    func regeneratePIN() {
        pin = Self.generatePIN()
        server.currentPIN = pin
        nativeServer.currentPIN = pin
        if isRunning {
            disconnectViewer()
        }
    }

    func start() {
        guard !isRunning else { return }
        lastError = nil
        refreshPermissions()
        updateLocalURL()
        print("[MacScreenShare] App path: \(Bundle.main.bundlePath)")
        print("[MacScreenShare] Native: \(nativeAddress)  Web: \(localURL)  PIN: \(pin)")

        if !hasAccessibilityPermission {
            _ = InputInjector.isAccessibilityTrusted(prompt: true)
            refreshPermissions()
        }

        webRTC.updateParameters(
            maxBitrateBps: bitrateMbps * 1_000_000,
            maxFramerate: targetFPS,
            qualityMode: qualityMode
        )

        statusText = "Creating virtual display…"
        guard let displayID = displayManager.create(preset: displayPreset, refreshRate: Double(targetFPS)) else {
            let msg = "Failed to create CGVirtualDisplay."
            print("[MacScreenShare] ERROR: \(msg)")
            lastError = msg
            statusText = "Error"
            return
        }
        print("[MacScreenShare] Created virtual displayID=\(displayID) preset=\(displayPreset.rawValue) fps=\(targetFPS)")

        server.currentPIN = pin
        nativeServer.currentPIN = pin
        do {
            try server.start(port: httpPort)
            try nativeServer.start(port: nativePort)
            print("[MacScreenShare] Native server listening on \(nativeAddress) (Bonjour: _macscreenshare._tcp)")
            print("[MacScreenShare] Web fallback listening on \(localURL)")
        } catch {
            server.stop()
            nativeServer.stop()
            displayManager.destroy()
            let msg = "Server failed: \(error.localizedDescription)"
            print("[MacScreenShare] ERROR: \(msg)")
            lastError = msg
            statusText = "Error"
            return
        }

        isRunning = true
        statusText = "Starting capture…"

        Task {
            do {
                try await captureManager.start(
                    displayID: displayID,
                    width: displayPreset.streamWidth,
                    height: displayPreset.streamHeight,
                    fps: targetFPS,
                    showsCursor: !localCursor,
                    capturesAudio: audioForwardingEnabled
                )
                hasScreenPermission = true
                updateStatusText()
                print("[MacScreenShare] READY — Native: \(nativeAddress) | Web: \(localURL) | PIN: \(pin)")
            } catch {
                print("[MacScreenShare] ERROR starting capture: \(error.localizedDescription)")
                self.lastError = error.localizedDescription
                self.stop()
            }
        }
    }

    func stop() {
        nativeConnected = false
        webRTCConnected = false
        viewerConnected = false
        isRunning = false
        statusText = "Stopped"
        clipboardSync.stop()
        inputInjector.releaseAll()
        PipelineDiagnostics.shared.stop()
        vtEncoder.stop()
        nativeServer.stop()
        webRTC.closeSession()
        server.stop()
        displayManager.destroy()
        Task {
            await captureManager.stop()
        }
    }

    func disconnectViewer() {
        nativeConnected = false
        webRTCConnected = false
        viewerConnected = false
        clipboardSync.stop()
        inputInjector.releaseAll()
        PipelineDiagnostics.shared.stop()
        vtEncoder.stop()
        nativeServer.disconnectClient()
        webRTC.closeSession()
        server.invalidateSessions()
        if isRunning {
            statusText = "Waiting for Windows viewer…"
        }
    }

    func copyURL() {
        NSPasteboard.general.clearContents()
        NSPasteboard.general.setString(localURL, forType: .string)
    }

    func copyNativeAddress() {
        NSPasteboard.general.clearContents()
        NSPasteboard.general.setString(nativeAddress, forType: .string)
    }

    func copyPIN() {
        NSPasteboard.general.clearContents()
        NSPasteboard.general.setString(pin, forType: .string)
    }

    func openDisplaySettings() {
        if let url = URL(string: "x-apple.systempreferences:com.apple.Displays-Settings.extension") {
            NSWorkspace.shared.open(url)
        }
    }

    private func configureNativeEncoder() {
        PipelineDiagnostics.shared.setConfig(codec: codec.rawValue, fps: targetFPS, targetMbps: bitrateMbps)
        vtEncoder.configure(
            width: displayPreset.streamWidth,
            height: displayPreset.streamHeight,
            fps: targetFPS,
            bitrateMbps: bitrateMbps,
            codec: codec
        )
    }

    private func nativeConfigDict() -> [String: Any] {
        [
            "codec": codec.rawValue,
            "width": displayPreset.streamWidth,
            "height": displayPreset.streamHeight,
            "logicalWidth": displayPreset.logicalWidth,
            "logicalHeight": displayPreset.logicalHeight,
            "fps": targetFPS,
            "bitrateMbps": bitrateMbps,
            "localCursor": localCursor,
            "clipboardSync": clipboardSyncEnabled,
            "audio": audioForwardingEnabled,
            "audioSampleRate": 48000,
            "audioChannels": 2,
            "audioFormat": "s16le"
        ]
    }

    private func sendNativeConfig() {
        nativeServer.sendConfigUpdate(nativeConfigDict())
    }

    private func updateStatusText() {
        viewerConnected = nativeConnected || webRTCConnected
        if nativeConnected {
            statusText = "Native \(codec.rawValue.uppercased()) \(displayPreset.streamHeight)p @ \(targetFPS)"
        } else if webRTCConnected {
            statusText = "Web \(displayPreset.logicalWidth)×\(displayPreset.logicalHeight) → \(displayPreset.streamHeight)p @ \(targetFPS)"
        } else if isRunning {
            statusText = "Waiting for Windows viewer…"
        } else {
            statusText = "Stopped"
        }
    }

    private func restartCaptureOnly() async {
        guard isRunning, let displayID = displayManager.displayID else { return }
        do {
            try await captureManager.start(
                displayID: displayID,
                width: displayPreset.streamWidth,
                height: displayPreset.streamHeight,
                fps: targetFPS,
                showsCursor: !localCursor,
                capturesAudio: audioForwardingEnabled
            )
            updateStatusText()
        } catch {
            lastError = error.localizedDescription
            print("[MacScreenShare] ERROR restarting capture: \(error.localizedDescription)")
        }
    }

    private func restartCaptureAndDisplay() async {
        guard isRunning else { return }
        statusText = "Applying display mode…"
        await captureManager.stop()
        guard let displayID = displayManager.create(preset: displayPreset, refreshRate: Double(targetFPS)) else {
            lastError = "Failed to recreate virtual display."
            stop()
            return
        }
        print("[MacScreenShare] Switched virtual displayID=\(displayID) preset=\(displayPreset.rawValue) fps=\(targetFPS)")
        do {
            try await captureManager.start(
                displayID: displayID,
                width: displayPreset.streamWidth,
                height: displayPreset.streamHeight,
                fps: targetFPS,
                showsCursor: !localCursor,
                capturesAudio: audioForwardingEnabled
            )
            if nativeConnected {
                configureNativeEncoder()
                sendNativeConfig()
            }
            sendViewerConfig()
            updateStatusText()
        } catch {
            lastError = error.localizedDescription
            stop()
        }
    }

    private func sendViewerConfig() {
        sendSignal([
            "type": "config",
            "localCursor": localCursor,
            "fps": targetFPS,
            "streamWidth": displayPreset.streamWidth,
            "streamHeight": displayPreset.streamHeight
        ])
    }

    private func updateLocalURL() {
        let ip = LocalServer.localIPv4Address() ?? "127.0.0.1"
        localURL = "http://\(ip):\(httpPort)"
        nativeAddress = "\(ip):\(nativePort)"
    }

    private func setupCallbacks() {
        inputInjector.mapCtrlToCmd = mapCtrlToCmd
        inputInjector.mapAltToOption = mapAltToOption
        inputInjector.onRequestKeyframe = { [weak self] in
            self?.vtEncoder.requestKeyframe()
        }

        clipboardSync.onLocalTextChanged = { [weak self] text in
            guard let self, self.clipboardSyncEnabled, self.nativeServer.hasAuthenticatedClient else { return }
            self.nativeServer.sendClipboardText(text)
        }

        displayManager.onTerminated = { [weak self] in
            Task { @MainActor in
                self?.lastError = "Virtual display was terminated by macOS."
                self?.stop()
            }
        }

        captureManager.onFrame = { [weak self] pixelBuffer, timeNs in
            guard let self else { return }
            if self.nativeServer.hasAuthenticatedClient {
                self.vtEncoder.encode(pixelBuffer: pixelBuffer, timeStampNs: timeNs)
            }
            self.webRTC.pushFrame(pixelBuffer, timeStampNs: timeNs)
        }

        captureManager.onAudioPCM = { [weak self] pcm, tsUs in
            guard let self, self.nativeServer.hasAuthenticatedClient else { return }
            self.nativeServer.sendAudioPCM(pcm, timestampUs: tsUs)
        }

        captureManager.onError = { [weak self] error in
            Task { @MainActor in
                self?.lastError = "Capture error: \(error.localizedDescription)"
                self?.stop()
            }
        }

        // Direct VideoToolbox -> Native Windows viewer
        vtEncoder.onEncodedFrame = { [weak self] annexB, isKeyframe, tsUs in
            self?.nativeServer.sendVideoFrame(annexB: annexB, isKeyframe: isKeyframe, timestampUs: tsUs)
        }

        nativeServer.streamConfigProvider = { [weak self] in
            var result: [String: Any] = [:]
            if Thread.isMainThread {
                result = MainActor.assumeIsolated { self?.nativeConfigDict() ?? [:] }
            } else {
                let sema = DispatchSemaphore(value: 0)
                Task { @MainActor in
                    result = self?.nativeConfigDict() ?? [:]
                    sema.signal()
                }
                sema.wait()
            }
            return result
        }

        nativeServer.onClientAuthenticated = { [weak self] in
            Task { @MainActor in
                guard let self, self.isRunning else { return }
                self.nativeConnected = true
                if self.clipboardSyncEnabled {
                    self.clipboardSync.start()
                }
                PipelineDiagnostics.shared.start()
                self.configureNativeEncoder()
                self.updateStatusText()
            }
        }

        nativeServer.onClientDisconnected = { [weak self] in
            Task { @MainActor in
                guard let self else { return }
                self.nativeConnected = false
                self.clipboardSync.stop()
                PipelineDiagnostics.shared.stop()
                self.vtEncoder.stop()
                self.inputInjector.releaseAll()
                self.updateStatusText()
            }
        }

        nativeServer.onInputJSON = { [weak self] data in
            guard let self else { return }
            self.inputInjector.handleJSON(data) { [weak self] in
                self?.displayManager.bounds() ?? .zero
            }
        }

        nativeServer.onClipboardText = { [weak self] text in
            guard let self else { return }
            Task { @MainActor in
                guard self.clipboardSyncEnabled else { return }
                self.clipboardSync.applyRemoteText(text)
            }
        }

        nativeServer.onRequestKeyframe = { [weak self] in
            self?.vtEncoder.requestKeyframe()
        }

        nativeServer.onError = { [weak self] error in
            Task { @MainActor in
                self?.lastError = "Native server error: \(error.localizedDescription)"
            }
        }

        // WebRTC fallback viewer callbacks
        webRTC.onLocalDescription = { [weak self] sdp in
            let type = sdp.type == .offer ? "offer" : "answer"
            self?.sendSignal(["type": type, "sdp": sdp.sdp])
        }

        webRTC.onLocalCandidate = { [weak self] candidate in
            self?.sendSignal([
                "type": "candidate",
                "candidate": candidate.sdp,
                "sdpMid": candidate.sdpMid ?? "",
                "sdpMLineIndex": candidate.sdpMLineIndex
            ])
        }

        webRTC.onConnectionStateChange = { [weak self] state in
            Task { @MainActor in
                guard let self, self.isRunning else { return }
                switch state {
                case .connected:
                    self.webRTCConnected = true
                    self.updateStatusText()
                    self.sendViewerConfig()
                case .connecting:
                    if !self.nativeConnected {
                        self.statusText = "Connecting WebRTC…"
                    }
                case .disconnected, .failed, .closed:
                    self.webRTCConnected = false
                    if !self.nativeConnected {
                        self.inputInjector.releaseAll()
                    }
                    self.updateStatusText()
                default:
                    break
                }
            }
        }

        webRTC.onDataChannelMessage = { [weak self] data in
            guard let self else { return }
            self.inputInjector.handleJSON(data) { [weak self] in
                self?.displayManager.bounds() ?? .zero
            }
        }

        server.onWebSocketOpen = { [weak self] _ in
            Task { @MainActor in
                guard let self, self.isRunning else { return }
                if !self.nativeConnected {
                    self.statusText = "Negotiating WebRTC…"
                }
                self.sendViewerConfig()
                self.webRTC.startSession()
            }
        }

        server.onWebSocketText = { [weak self] text in
            self?.handleSignalText(text)
        }

        server.onWebSocketClose = { [weak self] in
            Task { @MainActor in
                guard let self else { return }
                self.webRTCConnected = false
                if !self.nativeConnected {
                    self.inputInjector.releaseAll()
                }
                self.webRTC.closeSession()
                self.updateStatusText()
            }
        }

        server.onError = { [weak self] error in
            Task { @MainActor in
                self?.lastError = "Network error: \(error.localizedDescription)"
            }
        }
    }

    private func sendSignal(_ dict: [String: Any]) {
        guard let data = try? JSONSerialization.data(withJSONObject: dict),
              let text = String(data: data, encoding: .utf8) else {
            return
        }
        server.sendWebSocketText(text)
    }

    private func handleSignalText(_ text: String) {
        guard let data = text.data(using: .utf8),
              let json = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
              let type = json["type"] as? String else {
            return
        }

        switch type {
        case "answer":
            if let sdp = json["sdp"] as? String {
                webRTC.setRemoteAnswer(sdp: sdp)
            }
        case "candidate":
            if let candidate = json["candidate"] as? String {
                let sdpMid = json["sdpMid"] as? String
                let sdpMLineIndex = Int32((json["sdpMLineIndex"] as? Int) ?? 0)
                webRTC.addRemoteCandidate(sdp: candidate, sdpMid: sdpMid, sdpMLineIndex: sdpMLineIndex)
            }
        default:
            break
        }
    }

    private static func generatePIN() -> String {
        String(format: "%06d", Int.random(in: 0...999_999))
    }
}
