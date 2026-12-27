import Foundation
import CoreVideo
import WebRTC

enum StreamQualityMode: String, CaseIterable, Identifiable {
    case smoothVideo = "smooth"
    case balanced = "balanced"
    case sharpText = "sharp"

    var id: String { rawValue }

    var label: String {
        switch self {
        case .smoothVideo: return "Smooth Video (Lock FPS)"
        case .balanced:    return "Balanced"
        case .sharpText:   return "Sharp Text (Lock Res)"
        }
    }

    var degradationPreference: RTCDegradationPreference {
        switch self {
        case .smoothVideo: return .maintainFramerate
        case .balanced:    return .balanced
        case .sharpText:   return .maintainResolution
        }
    }
}

final class WebRTCManager: NSObject {
    private static let sslInitialized: Bool = {
        RTCInitializeSSL()
        return true
    }()

    private let factory: RTCPeerConnectionFactory
    private let videoSource: RTCVideoSource
    private let videoTrack: RTCVideoTrack
    private let capturer = RTCVideoCapturer()

    private var peerConnection: RTCPeerConnection?
    private var inputChannel: RTCDataChannel?
    private var mouseChannel: RTCDataChannel?
    private var videoSender: RTCRtpSender?

    var onLocalDescription: ((RTCSessionDescription) -> Void)?
    var onLocalCandidate: ((RTCIceCandidate) -> Void)?
    var onConnectionStateChange: ((RTCPeerConnectionState) -> Void)?
    var onDataChannelMessage: ((Data) -> Void)?

    var maxBitrateBps: Int = 35_000_000
    var maxFramerate: Int = 120
    var qualityMode: StreamQualityMode = .smoothVideo

    override init() {
        _ = Self.sslInitialized
        let encoderFactory = RTCDefaultVideoEncoderFactory()
        let decoderFactory = RTCDefaultVideoDecoderFactory()
        self.factory = RTCPeerConnectionFactory(encoderFactory: encoderFactory, decoderFactory: decoderFactory)
        self.videoSource = factory.videoSource(forScreenCast: true)
        self.videoTrack = factory.videoTrack(with: videoSource, trackId: "screen0")
        super.init()
    }

    func pushFrame(_ pixelBuffer: CVPixelBuffer, timeStampNs: Int64) {
        guard peerConnection != nil else { return }
        let rtcBuffer = RTCCVPixelBuffer(pixelBuffer: pixelBuffer)
        let frame = RTCVideoFrame(buffer: rtcBuffer, rotation: ._0, timeStampNs: timeStampNs)
        videoSource.capturer(capturer, didCapture: frame)
    }

    func updateParameters(maxBitrateBps: Int, maxFramerate: Int, qualityMode: StreamQualityMode) {
        self.maxBitrateBps = maxBitrateBps
        self.maxFramerate = maxFramerate
        self.qualityMode = qualityMode
        configureVideoParameters(sender: videoSender)
    }

    func startSession() {
        closeSession()

        let config = RTCConfiguration()
        config.iceServers = []
        config.sdpSemantics = .unifiedPlan
        config.continualGatheringPolicy = .gatherContinually
        config.tcpCandidatePolicy = .disabled

        let constraints = RTCMediaConstraints(mandatoryConstraints: nil, optionalConstraints: nil)
        guard let pc = factory.peerConnection(with: config, constraints: constraints, delegate: self) else {
            return
        }
        self.peerConnection = pc

        let sender = pc.add(videoTrack, streamIds: ["screen-stream"])
        self.videoSender = sender
        configureVideoParameters(sender: sender)

        // Prefer H.264 (hardware VideoToolbox on Apple Silicon + hardware decode on Windows AMD/NVIDIA).
        // Call `setCodecPreferences:error:` explicitly because WebRTC's deprecated non-throwing overload
        // collides with the throwing overload in Swift.
        if let transceiver = pc.transceivers.first(where: { $0.mediaType == .video }) {
            let codecs = factory.rtpSenderCapabilities(forKind: kRTCMediaStreamTrackKindVideo).codecs
            let h264 = codecs.filter { $0.name.lowercased() == "h264" }
            let others = codecs.filter { $0.name.lowercased() != "h264" }
            if !h264.isEmpty {
                let ordered = h264 + others
                let selector = NSSelectorFromString("setCodecPreferences:error:")
                if let impl = (transceiver as AnyObject).method(for: selector) {
                    typealias SetCodecPrefsFn = @convention(c) (AnyObject, Selector, NSArray, AutoreleasingUnsafeMutablePointer<NSError?>?) -> ObjCBool
                    let fn = unsafeBitCast(impl, to: SetCodecPrefsFn.self)
                    var codecError: NSError?
                    let ok = fn(transceiver, selector, ordered as NSArray, &codecError)
                    if !ok.boolValue, let codecError {
                        print("[WebRTC] setCodecPreferences warning: \(codecError.localizedDescription)")
                    }
                }
            }
        }

        // Reliable ordered channel for clicks, scroll, keyboard, and control events.
        let inputConfig = RTCDataChannelConfiguration()
        inputConfig.isOrdered = true
        self.inputChannel = pc.dataChannel(forLabel: "input", configuration: inputConfig)
        self.inputChannel?.delegate = self

        // Unreliable unordered channel for high-frequency mouse moves (zero head-of-line blocking).
        let mouseConfig = RTCDataChannelConfiguration()
        mouseConfig.isOrdered = false
        mouseConfig.maxRetransmits = 0
        self.mouseChannel = pc.dataChannel(forLabel: "mouse", configuration: mouseConfig)
        self.mouseChannel?.delegate = self

        let offerConstraints = RTCMediaConstraints(
            mandatoryConstraints: [
                kRTCMediaConstraintsOfferToReceiveAudio: kRTCMediaConstraintsValueFalse,
                kRTCMediaConstraintsOfferToReceiveVideo: kRTCMediaConstraintsValueFalse
            ],
            optionalConstraints: nil
        )

        pc.offer(for: offerConstraints) { [weak self] sdp, error in
            guard let self, let sdp, error == nil else { return }
            let tunedSDPString = Self.applyBitrateHints(to: sdp.sdp, maxBitrateBps: self.maxBitrateBps)
            let tunedSDP = RTCSessionDescription(type: sdp.type, sdp: tunedSDPString)
            pc.setLocalDescription(tunedSDP) { [weak self] setErr in
                guard let self else { return }
                if let setErr {
                    print("[WebRTC] setLocalDescription with hints failed: \(setErr.localizedDescription), retrying unmodified")
                    pc.setLocalDescription(sdp) { [weak self] fallbackErr in
                        guard let self, fallbackErr == nil else { return }
                        self.onLocalDescription?(sdp)
                    }
                    return
                }
                self.onLocalDescription?(tunedSDP)
            }
        }
    }

    func setRemoteAnswer(sdp: String) {
        guard let pc = peerConnection else { return }
        let desc = RTCSessionDescription(type: .answer, sdp: sdp)
        pc.setRemoteDescription(desc) { _ in }
    }

    func addRemoteCandidate(sdp: String, sdpMid: String?, sdpMLineIndex: Int32) {
        guard let pc = peerConnection else { return }
        let candidate = RTCIceCandidate(sdp: sdp, sdpMLineIndex: sdpMLineIndex, sdpMid: sdpMid)
        pc.add(candidate) { _ in }
    }

    func closeSession() {
        inputChannel?.delegate = nil
        inputChannel?.close()
        inputChannel = nil

        mouseChannel?.delegate = nil
        mouseChannel?.close()
        mouseChannel = nil

        videoSender = nil

        peerConnection?.delegate = nil
        peerConnection?.close()
        peerConnection = nil
    }

    private func configureVideoParameters(sender: RTCRtpSender?) {
        guard let sender else { return }
        let params = sender.parameters
        params.degradationPreference = NSNumber(value: qualityMode.degradationPreference.rawValue)
        if let encoding = params.encodings.first {
            encoding.maxBitrateBps = NSNumber(value: maxBitrateBps)
            encoding.minBitrateBps = NSNumber(value: min(maxBitrateBps / 4, 8_000_000))
            encoding.maxFramerate = NSNumber(value: maxFramerate)
            encoding.networkPriority = .high
            encoding.bitratePriority = 4.0
        }
        sender.parameters = params
    }

    /// Injects LAN bitrate floor/start/ceiling hints into H.264 SDP so WebRTC starts crisp immediately
    /// instead of slowly ramping up from ~300 kbps during YouTube video or window scrolling.
    private static func applyBitrateHints(to sdp: String, maxBitrateBps: Int) -> String {
        let maxKbps = max(2000, maxBitrateBps / 1000)
        let startKbps = max(2000, Int(Double(maxKbps) * 0.65))
        let minKbps = max(1500, Int(Double(maxKbps) * 0.25))

        let lines = sdp.components(separatedBy: "\r\n")
        var h264Payloads = Set<String>()
        for line in lines {
            if line.hasPrefix("a=rtpmap:") && line.lowercased().contains("h264/90000") {
                let rest = line.dropFirst("a=rtpmap:".count)
                if let pt = rest.split(separator: " ").first {
                    h264Payloads.insert(String(pt))
                }
            }
        }

        var output: [String] = []
        var inVideo = false
        var addedBand = false

        for line in lines {
            if line.hasPrefix("m=") {
                inVideo = line.hasPrefix("m=video")
                addedBand = false
                output.append(line)
                continue
            }

            if inVideo && !addedBand && line.hasPrefix("c=") {
                output.append(line)
                output.append("b=AS:\(maxKbps)")
                addedBand = true
                continue
            }

            if inVideo && line.hasPrefix("b=AS:") {
                continue
            }

            if inVideo && line.hasPrefix("a=fmtp:") {
                let rest = line.dropFirst("a=fmtp:".count)
                if let pt = rest.split(separator: " ").first, h264Payloads.contains(String(pt)) {
                    var updated = line
                    if !updated.contains("x-google-max-bitrate") {
                        updated += ";x-google-min-bitrate=\(minKbps);x-google-start-bitrate=\(startKbps);x-google-max-bitrate=\(maxKbps)"
                    }
                    output.append(updated)
                    continue
                }
            }

            output.append(line)
        }

        return output.joined(separator: "\r\n")
    }
}

extension WebRTCManager: RTCPeerConnectionDelegate {
    func peerConnection(_ peerConnection: RTCPeerConnection, didChange stateChanged: RTCSignalingState) {}

    func peerConnection(_ peerConnection: RTCPeerConnection, didAdd stream: RTCMediaStream) {}

    func peerConnection(_ peerConnection: RTCPeerConnection, didRemove stream: RTCMediaStream) {}

    func peerConnectionShouldNegotiate(_ peerConnection: RTCPeerConnection) {}

    func peerConnection(_ peerConnection: RTCPeerConnection, didChange newState: RTCIceConnectionState) {}

    func peerConnection(_ peerConnection: RTCPeerConnection, didChange newState: RTCIceGatheringState) {}

    func peerConnection(_ peerConnection: RTCPeerConnection, didChange newState: RTCPeerConnectionState) {
        onConnectionStateChange?(newState)
    }

    func peerConnection(_ peerConnection: RTCPeerConnection, didGenerate candidate: RTCIceCandidate) {
        onLocalCandidate?(candidate)
    }

    func peerConnection(_ peerConnection: RTCPeerConnection, didRemove candidates: [RTCIceCandidate]) {}

    func peerConnection(_ peerConnection: RTCPeerConnection, didOpen dataChannel: RTCDataChannel) {
        dataChannel.delegate = self
        if dataChannel.label == "mouse" {
            self.mouseChannel = dataChannel
        } else {
            self.inputChannel = dataChannel
        }
    }
}

extension WebRTCManager: RTCDataChannelDelegate {
    func dataChannelDidChangeState(_ dataChannel: RTCDataChannel) {}

    func dataChannel(_ dataChannel: RTCDataChannel, didReceiveMessageWith buffer: RTCDataBuffer) {
        guard !buffer.isBinary else { return }
        onDataChannelMessage?(buffer.data)
    }
}
