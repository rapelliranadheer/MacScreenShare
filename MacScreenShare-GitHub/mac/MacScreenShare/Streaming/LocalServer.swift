import Foundation
import Network
import CryptoKit

final class LocalServer {
    private let queue = DispatchQueue(label: "com.local.MacScreenShare.server", qos: .userInitiated)
    private var listener: NWListener?
    private var activeWebSocket: WebSocketSession?

    private(set) var port: UInt16 = 8080
    var currentPIN: String = "000000"
    private var validTokens = Set<String>()
    private var failedAttempts: [Date] = []

    var onWebSocketOpen: ((WebSocketSession) -> Void)?
    var onWebSocketText: ((String) -> Void)?
    var onWebSocketClose: (() -> Void)?
    var onError: ((Error) -> Void)?

    func start(port: UInt16 = 8080) throws {
        stop()
        self.port = port

        guard let nwPort = NWEndpoint.Port(rawValue: port) else {
            throw NSError(domain: "LocalServer", code: 1, userInfo: [NSLocalizedDescriptionKey: "Invalid port \(port)"])
        }

        let parameters = NWParameters.tcp
        parameters.allowLocalEndpointReuse = true
        let listener = try NWListener(using: parameters, on: nwPort)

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
        activeWebSocket?.close()
        activeWebSocket = nil
        listener?.cancel()
        listener = nil
        validTokens.removeAll()
        failedAttempts.removeAll()
    }

    func invalidateSessions() {
        queue.async { [weak self] in
            self?.validTokens.removeAll()
            self?.activeWebSocket?.close()
            self?.activeWebSocket = nil
        }
    }

    func sendWebSocketText(_ text: String) {
        queue.async { [weak self] in
            self?.activeWebSocket?.sendText(text)
        }
    }

    private func handleConnection(_ connection: NWConnection) {
        connection.start(queue: queue)
        receiveHTTPRequest(on: connection, buffer: Data())
    }

    private func receiveHTTPRequest(on connection: NWConnection, buffer: Data) {
        connection.receive(minimumIncompleteLength: 1, maximumLength: 65536) { [weak self] data, _, isComplete, error in
            guard let self else {
                connection.cancel()
                return
            }

            if error != nil {
                connection.cancel()
                return
            }

            var accumulated = buffer
            if let data { accumulated.append(data) }

            let separator = Data("\r\n\r\n".utf8)
            guard let headerEndRange = accumulated.range(of: separator) else {
                if isComplete || accumulated.count > 65536 {
                    connection.cancel()
                } else {
                    self.receiveHTTPRequest(on: connection, buffer: accumulated)
                }
                return
            }

            let headerData = accumulated.subdata(in: 0..<headerEndRange.lowerBound)
            let bodyStart = headerEndRange.upperBound
            guard let headerText = String(data: headerData, encoding: .utf8) else {
                self.sendHTTPResponse(on: connection, status: "400 Bad Request", contentType: "text/plain", body: Data("Bad Request".utf8))
                return
            }

            let lines = headerText.components(separatedBy: "\r\n")
            guard let requestLine = lines.first else {
                connection.cancel()
                return
            }

            let parts = requestLine.split(separator: " ", omittingEmptySubsequences: true)
            guard parts.count >= 2 else {
                connection.cancel()
                return
            }

            let method = String(parts[0])
            let rawTarget = String(parts[1])
            let components = URLComponents(string: "http://localhost\(rawTarget)")
            let path = components?.path ?? rawTarget

            var headers: [String: String] = [:]
            for line in lines.dropFirst() {
                if let colon = line.firstIndex(of: ":") {
                    let key = line[..<colon].trimmingCharacters(in: .whitespaces).lowercased()
                    let val = line[line.index(after: colon)...].trimmingCharacters(in: .whitespaces)
                    headers[key] = val
                }
            }

            let contentLength = Int(headers["content-length"] ?? "0") ?? 0
            let currentBodyCount = accumulated.count - bodyStart
            if contentLength > currentBodyCount && !isComplete {
                self.receiveHTTPRequest(on: connection, buffer: accumulated)
                return
            }

            let body = contentLength > 0
                ? accumulated.subdata(in: bodyStart..<min(bodyStart + contentLength, accumulated.count))
                : Data()

            self.routeRequest(
                connection: connection,
                method: method,
                path: path,
                queryItems: components?.queryItems ?? [],
                headers: headers,
                body: body,
                leftover: accumulated.subdata(in: min(bodyStart + contentLength, accumulated.count)..<accumulated.count)
            )
        }
    }

    private func routeRequest(
        connection: NWConnection,
        method: String,
        path: String,
        queryItems: [URLQueryItem],
        headers: [String: String],
        body: Data,
        leftover: Data
    ) {
        if method == "GET" && path == "/ws" {
            let token = queryItems.first(where: { $0.name == "token" })?.value ?? ""
            guard validTokens.contains(token) else {
                sendHTTPResponse(on: connection, status: "401 Unauthorized", contentType: "application/json", body: Data("{\"error\":\"unauthorized\"}".utf8))
                return
            }
            guard let wsKey = headers["sec-websocket-key"],
                  headers["upgrade"]?.lowercased() == "websocket" else {
                sendHTTPResponse(on: connection, status: "400 Bad Request", contentType: "text/plain", body: Data("Expected WebSocket upgrade".utf8))
                return
            }
            upgradeToWebSocket(connection: connection, clientKey: wsKey, leftover: leftover)
            return
        }

        if method == "POST" && path == "/api/pair" {
            handlePairRequest(connection: connection, body: body)
            return
        }

        if method == "GET" {
            switch path {
            case "/", "/index.html":
                serveBundledAsset(connection: connection, name: "index", ext: "html", contentType: "text/html; charset=utf-8")
            case "/style.css":
                serveBundledAsset(connection: connection, name: "style", ext: "css", contentType: "text/css; charset=utf-8")
            case "/app.js":
                serveBundledAsset(connection: connection, name: "app", ext: "js", contentType: "application/javascript; charset=utf-8")
            case "/favicon.ico":
                sendHTTPResponse(on: connection, status: "204 No Content", contentType: "image/x-icon", body: Data())
            default:
                sendHTTPResponse(on: connection, status: "404 Not Found", contentType: "text/plain", body: Data("Not Found".utf8))
            }
            return
        }

        sendHTTPResponse(on: connection, status: "405 Method Not Allowed", contentType: "text/plain", body: Data("Method Not Allowed".utf8))
    }

    private func handlePairRequest(connection: NWConnection, body: Data) {
        let now = Date()
        failedAttempts.removeAll { now.timeIntervalSince($0) > 30 }
        if failedAttempts.count >= 5 {
            sendHTTPResponse(
                on: connection,
                status: "429 Too Many Requests",
                contentType: "application/json",
                body: Data("{\"error\":\"Too many attempts. Wait 30 seconds.\"}".utf8)
            )
            return
        }

        guard let json = try? JSONSerialization.jsonObject(with: body) as? [String: Any],
              let pin = (json["pin"] as? String)?.trimmingCharacters(in: .whitespacesAndNewlines) else {
            sendHTTPResponse(
                on: connection,
                status: "400 Bad Request",
                contentType: "application/json",
                body: Data("{\"error\":\"Missing PIN\"}".utf8)
            )
            return
        }

        guard pin == currentPIN else {
            failedAttempts.append(now)
            sendHTTPResponse(
                on: connection,
                status: "403 Forbidden",
                contentType: "application/json",
                body: Data("{\"error\":\"Invalid PIN\"}".utf8)
            )
            return
        }

        failedAttempts.removeAll()
        let token = Self.randomToken()
        validTokens.insert(token)
        let responseBody = "{\"token\":\"\(token)\"}"
        sendHTTPResponse(on: connection, status: "200 OK", contentType: "application/json", body: Data(responseBody.utf8))
    }

    private func serveBundledAsset(connection: NWConnection, name: String, ext: String, contentType: String) {
        guard let url = Bundle.main.url(forResource: name, withExtension: ext),
              let data = try? Data(contentsOf: url) else {
            sendHTTPResponse(on: connection, status: "404 Not Found", contentType: "text/plain", body: Data("Asset missing: \(name).\(ext)".utf8))
            return
        }
        sendHTTPResponse(on: connection, status: "200 OK", contentType: contentType, body: data)
    }

    private func sendHTTPResponse(on connection: NWConnection, status: String, contentType: String, body: Data) {
        var header = "HTTP/1.1 \(status)\r\n"
        header += "Content-Type: \(contentType)\r\n"
        header += "Content-Length: \(body.count)\r\n"
        header += "Cache-Control: no-store\r\n"
        header += "Connection: close\r\n\r\n"

        var response = Data(header.utf8)
        response.append(body)

        connection.send(content: response, completion: .contentProcessed { _ in
            connection.cancel()
        })
    }

    private func upgradeToWebSocket(connection: NWConnection, clientKey: String, leftover: Data) {
        let magic = clientKey + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
        let digest = Insecure.SHA1.hash(data: Data(magic.utf8))
        let acceptKey = Data(digest).base64EncodedString()

        let response = [
            "HTTP/1.1 101 Switching Protocols",
            "Upgrade: websocket",
            "Connection: Upgrade",
            "Sec-WebSocket-Accept: \(acceptKey)",
            "\r\n"
        ].joined(separator: "\r\n")

        activeWebSocket?.close()
        let session = WebSocketSession(connection: connection, queue: queue, initialBuffer: leftover)
        session.onText = { [weak self] text in
            self?.onWebSocketText?(text)
        }
        session.onClose = { [weak self, weak session] in
            guard let self else { return }
            if self.activeWebSocket === session {
                self.activeWebSocket = nil
                self.onWebSocketClose?()
            }
        }
        activeWebSocket = session

        connection.send(content: Data(response.utf8), completion: .contentProcessed { [weak self, weak session] error in
            guard let self, let session else { return }
            if error != nil {
                session.close()
                return
            }
            session.startReading()
            self.onWebSocketOpen?(session)
        })
    }

    private static func randomToken() -> String {
        var bytes = [UInt8](repeating: 0, count: 24)
        _ = SecRandomCopyBytes(kSecRandomDefault, bytes.count, &bytes)
        return bytes.map { String(format: "%02x", $0) }.joined()
    }

    static func localIPv4Address() -> String? {
        var address: String?
        var ifaddr: UnsafeMutablePointer<ifaddrs>?
        guard getifaddrs(&ifaddr) == 0, let firstAddr = ifaddr else { return nil }
        defer { freeifaddrs(ifaddr) }

        for ptr in sequence(first: firstAddr, next: { $0.pointee.ifa_next }) {
            let flags = Int32(ptr.pointee.ifa_flags)
            let isUp = (flags & IFF_UP) != 0
            let isLoopback = (flags & IFF_LOOPBACK) != 0
            guard isUp && !isLoopback, let addr = ptr.pointee.ifa_addr else { continue }
            guard addr.pointee.sa_family == UInt8(AF_INET) else { continue }

            let name = String(cString: ptr.pointee.ifa_name)
            var hostname = [CChar](repeating: 0, count: Int(NI_MAXHOST))
            getnameinfo(addr, socklen_t(addr.pointee.sa_len), &hostname, socklen_t(hostname.count), nil, 0, NI_NUMERICHOST)
            let ip = String(cString: hostname)
            if name == "en0" {
                return ip
            }
            if address == nil && (ip.hasPrefix("192.168.") || ip.hasPrefix("10.") || ip.hasPrefix("172.")) {
                address = ip
            }
        }
        return address
    }
}

final class WebSocketSession {
    private let connection: NWConnection
    private let queue: DispatchQueue
    private var buffer: Data
    private var isClosed = false
    private var fragmentedOpcode: UInt8?
    private var fragmentedPayload = Data()

    var onText: ((String) -> Void)?
    var onClose: (() -> Void)?

    init(connection: NWConnection, queue: DispatchQueue, initialBuffer: Data) {
        self.connection = connection
        self.queue = queue
        self.buffer = initialBuffer
    }

    func startReading() {
        parseFrames()
        readMore()
    }

    func sendText(_ text: String) {
        sendFrame(opcode: 0x01, payload: Data(text.utf8))
    }

    func close() {
        guard !isClosed else { return }
        isClosed = true
        sendFrame(opcode: 0x08, payload: Data())
        connection.cancel()
        onClose?()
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
                self.isClosed = true
                self.connection.cancel()
                self.onClose?()
                return
            }
            self.readMore()
        }
    }

    private func parseFrames() {
        while buffer.count >= 2 {
            let b0 = buffer[buffer.startIndex]
            let b1 = buffer[buffer.startIndex + 1]
            let fin = (b0 & 0x80) != 0
            let opcode = b0 & 0x0F
            let masked = (b1 & 0x80) != 0
            var payloadLen = UInt64(b1 & 0x7F)
            var offset = 2

            if payloadLen == 126 {
                guard buffer.count >= 4 else { return }
                let hi = UInt64(buffer[buffer.startIndex + 2])
                let lo = UInt64(buffer[buffer.startIndex + 3])
                payloadLen = (hi << 8) | lo
                offset = 4
            } else if payloadLen == 127 {
                guard buffer.count >= 10 else { return }
                payloadLen = 0
                for i in 0..<8 {
                    payloadLen = (payloadLen << 8) | UInt64(buffer[buffer.startIndex + 2 + i])
                }
                offset = 10
            }

            let maskLen = masked ? 4 : 0
            let totalLen = offset + maskLen + Int(payloadLen)
            guard buffer.count >= totalLen else { return }

            let maskStart = buffer.startIndex + offset
            let payloadStart = maskStart + maskLen
            var payload = Data(buffer[payloadStart..<(buffer.startIndex + totalLen)])

            if masked {
                let mask = Array(buffer[maskStart..<payloadStart])
                for i in 0..<payload.count {
                    payload[payload.startIndex + i] ^= mask[i % 4]
                }
            }

            buffer.removeFirst(totalLen)

            switch opcode {
            case 0x00: // continuation
                fragmentedPayload.append(payload)
                if fin, let origOpcode = fragmentedOpcode {
                    if origOpcode == 0x01, let text = String(data: fragmentedPayload, encoding: .utf8) {
                        onText?(text)
                    }
                    fragmentedOpcode = nil
                    fragmentedPayload.removeAll()
                }
            case 0x01: // text
                if fin {
                    if let text = String(data: payload, encoding: .utf8) {
                        onText?(text)
                    }
                } else {
                    fragmentedOpcode = 0x01
                    fragmentedPayload = payload
                }
            case 0x08: // close
                close()
                return
            case 0x09: // ping
                sendFrame(opcode: 0x0A, payload: payload)
            case 0x0A: // pong
                break
            default:
                break
            }
        }
    }

    private func sendFrame(opcode: UInt8, payload: Data) {
        guard !isClosed || opcode == 0x08 else { return }
        var frame = Data()
        frame.append(0x80 | opcode)
        let count = payload.count
        if count < 126 {
            frame.append(UInt8(count))
        } else if count <= Int(UInt16.max) {
            frame.append(126)
            frame.append(UInt8((count >> 8) & 0xFF))
            frame.append(UInt8(count & 0xFF))
        } else {
            frame.append(127)
            let count64 = UInt64(count)
            for shift in stride(from: 56, through: 0, by: -8) {
                frame.append(UInt8((count64 >> shift) & 0xFF))
            }
        }
        frame.append(payload)
        connection.send(content: frame, completion: .contentProcessed { _ in })
    }
}
