import Foundation
import Network

/// Binary framing over a single TCP_NODELAY socket (port 8081 by default):
/// [1 byte msgType][4 bytes payloadLen BE][8 bytes timestampUs BE][payloadLen bytes payload]
enum NativeMessageType: UInt8 {
    case authReq       = 0x01
    case authOK        = 0x02
    case authErr       = 0x03
    case videoKeyframe = 0x10
    case videoFrame    = 0x11
    case inputJSON     = 0x20
    case configUpdate  = 0x30
    case ping          = 0x40
    case pong          = 0x41
    case clipboardText = 0x50
    case audioPCM      = 0x60
}

final class NativeStreamServer {
    private static let headerSize = 13

    private let queue = DispatchQueue(label: "com.local.MacScreenShare.native", qos: .userInteractive)
    private var listener: NWListener?
    private var client: NativeClientSession?
    private var failedAttempts: [Date] = []

    private(set) var port: UInt16 = 8081
    var currentPIN: String = "000000"
    var streamConfigProvider: (() -> [String: Any])?

    var onClientAuthenticated: (() -> Void)?
    var onClientDisconnected: (() -> Void)?
    var onInputJSON: ((Data) -> Void)?
    var onClipboardText: ((String) -> Void)?
    var onRequestKeyframe: (() -> Void)?
    var onError: ((Error) -> Void)?

    var hasAuthenticatedClient: Bool {
        client?.isAuthenticated == true
    }

    func start(port: UInt16 = 8081) throws {
        stop()
        self.port = port

        guard let nwPort = NWEndpoint.Port(rawValue: port) else {
            throw NSError(domain: "NativeStreamServer", code: 1, userInfo: [NSLocalizedDescriptionKey: "Invalid port \(port)"])
        }

        let tcpOptions = NWProtocolTCP.Options()
        tcpOptions.noDelay = true
        tcpOptions.enableKeepalive = true
        tcpOptions.keepaliveIdle = 5
        tcpOptions.keepaliveInterval = 2

        let params = NWParameters(tls: nil, tcp: tcpOptions)
        params.allowLocalEndpointReuse = true
        params.serviceClass = .interactiveVideo

        let listener = try NWListener(using: params, on: nwPort)

        // Advertise via Bonjour / mDNS so Windows can auto-discover the Mac without typing an IP.
        var txtRecord = NWTXTRecord()
        txtRecord["port"] = "\(port)"
        txtRecord["web"] = "8080"
        let serviceName = Host.current().localizedName ?? "MacScreenShare"
        listener.service = NWListener.Service(name: serviceName, type: "_macscreenshare._tcp", domain: "local.", txtRecord: txtRecord)

        listener.stateUpdateHandler = { [weak self] state in
            if case .failed(let error) = state {
                self?.onError?(error)
            }
        }
        listener.newConnectionHandler = { [weak self] connection in
            self?.handleConnection(connection)
        }
        listener.start(queue: queue)
        self.listener = listener
    }

    func stop() {
        client?.close()
        client = nil
        listener?.cancel()
        listener = nil
        failedAttempts.removeAll()
    }

    func disconnectClient() {
        queue.async { [weak self] in
            self?.client?.close()
            self?.client = nil
        }
    }

    func sendVideoFrame(annexB: Data, isKeyframe: Bool, timestampUs: UInt64) {
        queue.async { [weak self] in
            guard let self, let client = self.client, client.isAuthenticated else { return }
            let type: NativeMessageType = isKeyframe ? .videoKeyframe : .videoFrame
            let accepted = client.sendVideo(type: type, payload: annexB, timestampUs: timestampUs)
            if !accepted {
                // Backpressure triggered — request fresh IDR so latency never builds up.
                self.onRequestKeyframe?()
            }
        }
    }

    func sendConfigUpdate(_ dict: [String: Any]) {
        queue.async { [weak self] in
            guard let self, let client = self.client, client.isAuthenticated else { return }
            guard let data = try? JSONSerialization.data(withJSONObject: dict) else { return }
            client.sendControl(type: .configUpdate, payload: data, timestampUs: Self.nowUs())
        }
    }

    func sendClipboardText(_ text: String) {
        queue.async { [weak self] in
            guard let self, let client = self.client, client.isAuthenticated else { return }
            let data = Data(text.utf8)
            guard !data.isEmpty, data.count <= 256 * 1024 else { return }
            client.sendControl(type: .clipboardText, payload: data, timestampUs: Self.nowUs())
        }
    }

    func sendAudioPCM(_ pcmData: Data, timestampUs: UInt64) {
        queue.async { [weak self] in
            guard let self, let client = self.client, client.isAuthenticated else { return }
            client.sendAudio(payload: pcmData, timestampUs: timestampUs)
        }
    }

    private func handleConnection(_ connection: NWConnection) {
        let session = NativeClientSession(connection: connection, queue: queue)
        session.onMessage = { [weak self, weak session] type, timestampUs, payload in
            guard let self, let session else { return }
            self.handleMessage(from: session, type: type, timestampUs: timestampUs, payload: payload)
        }
        session.onClose = { [weak self, weak session] in
            guard let self else { return }
            if self.client === session {
                let wasAuth = session?.isAuthenticated == true
                self.client = nil
                if wasAuth {
                    self.onClientDisconnected?()
                }
            }
        }

        // Only replace previous client once authenticated or on new connection attempt.
        client?.close()
        client = session
        session.start()
    }

    private func handleMessage(from session: NativeClientSession, type: NativeMessageType, timestampUs: UInt64, payload: Data) {
        switch type {
        case .authReq:
            let now = Date()
            failedAttempts.removeAll { now.timeIntervalSince($0) > 30 }
            if failedAttempts.count >= 5 {
                let err = "{\"error\":\"Too many attempts. Wait 30 seconds.\"}"
                session.sendControl(type: .authErr, payload: Data(err.utf8), timestampUs: Self.nowUs())
                session.close()
                return
            }

            guard let json = try? JSONSerialization.jsonObject(with: payload) as? [String: Any],
                  let pin = (json["pin"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines),
                  pin == currentPIN else {
                failedAttempts.append(now)
                let err = "{\"error\":\"Invalid PIN\"}"
                session.sendControl(type: .authErr, payload: Data(err.utf8), timestampUs: Self.nowUs())
                session.close()
                return
            }

            failedAttempts.removeAll()
            session.isAuthenticated = true
            let config = streamConfigProvider?() ?? [:]
            let configData = (try? JSONSerialization.data(withJSONObject: config)) ?? Data("{}".utf8)
            session.sendControl(type: .authOK, payload: configData, timestampUs: Self.nowUs())
            print("[NativeServer] Windows viewer authenticated!")
            onClientAuthenticated?()

        case .inputJSON:
            guard session.isAuthenticated else { return }
            onInputJSON?(payload)

        case .ping:
            guard session.isAuthenticated else { return }
            session.sendControl(type: .pong, payload: Data(), timestampUs: timestampUs)

        case .clipboardText:
            guard session.isAuthenticated, payload.count <= 256 * 1024 else { return }
            if let text = String(data: payload, encoding: .utf8), !text.isEmpty {
                onClipboardText?(text)
            }

        default:
            break
        }
    }

    private static func nowUs() -> UInt64 {
        UInt64(ProcessInfo.processInfo.systemUptime * 1_000_000.0)
    }

    private final class NativeClientSession {
        private let connection: NWConnection
        private let queue: DispatchQueue
        private var buffer = Data()
        private var isClosed = false
        private var pendingVideoFrames = 0
        private var pendingAudioPackets = 0
        private var waitingForKeyframe = false

        var isAuthenticated = false
        var onMessage: ((NativeMessageType, UInt64, Data) -> Void)?
        var onClose: (() -> Void)?

        init(connection: NWConnection, queue: DispatchQueue) {
            self.connection = connection
            self.queue = queue
        }

        func start() {
            connection.stateUpdateHandler = { [weak self] state in
                switch state {
                case .failed, .cancelled:
                    self?.markClosed()
                default:
                    break
                }
            }
            connection.start(queue: queue)
            readMore()
        }

        func close() {
            guard !isClosed else { return }
            isClosed = true
            connection.cancel()
            onClose?()
        }

        func sendControl(type: NativeMessageType, payload: Data, timestampUs: UInt64) {
            guard !isClosed else { return }
            let packet = Self.pack(type: type, payload: payload, timestampUs: timestampUs)
            connection.send(content: packet, completion: .contentProcessed { _ in })
        }

        func sendAudio(payload: Data, timestampUs: UInt64) {
            guard !isClosed, pendingAudioPackets < 8 else { return }
            pendingAudioPackets += 1
            let packet = Self.pack(type: .audioPCM, payload: payload, timestampUs: timestampUs)
            connection.send(content: packet, completion: .contentProcessed { [weak self] error in
                guard let self else { return }
                self.pendingAudioPackets = max(0, self.pendingAudioPackets - 1)
                if error != nil {
                    self.markClosed()
                }
            })
        }

        /// Returns false if backpressure forced a drop and a fresh IDR keyframe should be requested.
        func sendVideo(type: NativeMessageType, payload: Data, timestampUs: UInt64) -> Bool {
            guard !isClosed else { return true }
            let isKeyframe = (type == .videoKeyframe)
            if isKeyframe {
                // Allow keyframes through to reset decoder cleanly after any drop.
                if pendingVideoFrames > 4 {
                    PipelineDiagnostics.shared.recordDroppedBackpressure(pendingFrames: pendingVideoFrames, waitingForIDR: waitingForKeyframe)
                    return true
                }
                waitingForKeyframe = false
            } else {
                if waitingForKeyframe {
                    PipelineDiagnostics.shared.recordDroppedBackpressure(pendingFrames: pendingVideoFrames, waitingForIDR: waitingForKeyframe)
                    return true
                }
                if pendingVideoFrames >= 2 {
                    waitingForKeyframe = true
                    PipelineDiagnostics.shared.recordDroppedBackpressure(pendingFrames: pendingVideoFrames, waitingForIDR: waitingForKeyframe)
                    return false
                }
            }

            pendingVideoFrames += 1
            let packet = Self.pack(type: type, payload: payload, timestampUs: timestampUs)
            PipelineDiagnostics.shared.recordSent(bytes: packet.count, isKeyframe: isKeyframe, pendingFrames: pendingVideoFrames)
            connection.send(content: packet, completion: .contentProcessed { [weak self] error in
                guard let self else { return }
                self.pendingVideoFrames = max(0, self.pendingVideoFrames - 1)
                PipelineDiagnostics.shared.updateBackpressureState(pendingFrames: self.pendingVideoFrames, waitingForIDR: self.waitingForKeyframe)
                if error != nil {
                    self.markClosed()
                }
            })
            return true
        }

        private func readMore() {
            guard !isClosed else { return }
            connection.receive(minimumIncompleteLength: 1, maximumLength: 65536) { [weak self] data, _, isComplete, error in
                guard let self, !self.isClosed else { return }
                if let data {
                    self.buffer.append(data)
                    self.parseFrames()
                }
                if isComplete || error != nil {
                    self.markClosed()
                    return
                }
                self.readMore()
            }
        }

        private func parseFrames() {
            while buffer.count >= NativeStreamServer.headerSize {
                let start = buffer.startIndex
                let rawType = buffer[start]
                var len: UInt32 = 0
                for i in 1..<5 {
                    len = (len << 8) | UInt32(buffer[start + i])
                }
                var ts: UInt64 = 0
                for i in 5..<13 {
                    ts = (ts << 8) | UInt64(buffer[start + i])
                }

                // Sanity cap on incoming client payloads (1 MB max for JSON input/auth)
                if len > 1_048_576 {
                    close()
                    return
                }

                let total = NativeStreamServer.headerSize + Int(len)
                guard buffer.count >= total else { return }

                let payload = len > 0
                    ? Data(buffer[(start + NativeStreamServer.headerSize)..<(start + total)])
                    : Data()
                buffer.removeFirst(total)

                if let type = NativeMessageType(rawValue: rawType) {
                    onMessage?(type, ts, payload)
                }
            }
        }

        private func markClosed() {
            guard !isClosed else { return }
            isClosed = true
            connection.cancel()
            onClose?()
        }

        private static func pack(type: NativeMessageType, payload: Data, timestampUs: UInt64) -> Data {
            var data = Data(capacity: NativeStreamServer.headerSize + payload.count)
            data.append(type.rawValue)
            var lenBE = UInt32(payload.count).bigEndian
            withUnsafeBytes(of: &lenBE) { data.append(contentsOf: $0) }
            var tsBE = timestampUs.bigEndian
            withUnsafeBytes(of: &tsBE) { data.append(contentsOf: $0) }
            data.append(payload)
            return data
        }
    }
}
