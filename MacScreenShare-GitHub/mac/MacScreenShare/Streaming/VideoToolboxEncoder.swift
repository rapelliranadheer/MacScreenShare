import Foundation
import CoreMedia
import CoreVideo
import VideoToolbox

enum VideoCodec: String, CaseIterable, Identifiable {
    case hevc = "hevc"
    case h264 = "h264"

    var id: String { rawValue }

    var label: String {
        switch self {
        case .hevc: return "HEVC (Sharper)"
        case .h264: return "H.264 (Compat)"
        }
    }

    var cmCodecType: CMVideoCodecType {
        switch self {
        case .hevc: return kCMVideoCodecType_HEVC
        case .h264: return kCMVideoCodecType_H264
        }
    }
}

final class VideoToolboxEncoder {
    private let queue = DispatchQueue(label: "com.local.MacScreenShare.vtencoder", qos: .userInteractive)
    private var session: VTCompressionSession?
    private var forceNextKeyframe = true
    private var submitLock = os_unfair_lock_s()
    private var submitTimesNs: [Int64: UInt64] = [:]

    private var width: Int32 = 1920
    private var height: Int32 = 1080
    private var fps: Int = 120
    private var bitrateBps: Int = 50_000_000
    private var codec: VideoCodec = .hevc

    /// Called on encoder callback queue with (annexBData, isKeyframe, timestampUs).
    var onEncodedFrame: ((Data, Bool, UInt64) -> Void)?

    private static let startCode = Data([0x00, 0x00, 0x00, 0x01])

    func configure(width: Int, height: Int, fps: Int, bitrateMbps: Int, codec: VideoCodec) {
        queue.async { [weak self] in
            guard let self else { return }
            self.width = Int32(width)
            self.height = Int32(height)
            self.fps = max(1, fps)
            self.bitrateBps = max(5, bitrateMbps) * 1_000_000
            self.codec = codec
            self.recreateSessionLocked()
        }
    }

    func requestKeyframe() {
        queue.async { [weak self] in
            self?.forceNextKeyframe = true
        }
    }

    func encode(pixelBuffer: CVPixelBuffer, timeStampNs: Int64) {
        queue.async { [weak self] in
            guard let self else { return }
            if self.session == nil {
                self.recreateSessionLocked()
            }
            guard let session = self.session else { return }

            let pts = CMTime(value: timeStampNs, timescale: 1_000_000_000)
            let duration = CMTime(value: 1, timescale: CMTimeScale(self.fps))

            var frameProps: [CFString: Any] = [:]
            if self.forceNextKeyframe {
                frameProps[kVTEncodeFrameOptionKey_ForceKeyFrame] = kCFBooleanTrue
                self.forceNextKeyframe = false
            }

            let submitNow = DispatchTime.now().uptimeNanoseconds
            os_unfair_lock_lock(&self.submitLock)
            self.submitTimesNs[timeStampNs] = submitNow
            if self.submitTimesNs.count > 120, let oldest = self.submitTimesNs.keys.min() {
                self.submitTimesNs.removeValue(forKey: oldest)
            }
            os_unfair_lock_unlock(&self.submitLock)

            let propsDict: CFDictionary? = frameProps.isEmpty ? nil : (frameProps as CFDictionary)
            let status = VTCompressionSessionEncodeFrame(
                session,
                imageBuffer: pixelBuffer,
                presentationTimeStamp: pts,
                duration: duration,
                frameProperties: propsDict,
                sourceFrameRefcon: nil,
                infoFlagsOut: nil
            )
            if status != noErr {
                os_unfair_lock_lock(&self.submitLock)
                self.submitTimesNs.removeValue(forKey: timeStampNs)
                os_unfair_lock_unlock(&self.submitLock)
                print("[VideoToolbox] EncodeFrame failed: \(status)")
            }
        }
    }

    func stop() {
        queue.async { [weak self] in
            self?.destroySessionLocked()
        }
    }

    private func destroySessionLocked() {
        if let session {
            VTCompressionSessionInvalidate(session)
            self.session = nil
        }
        os_unfair_lock_lock(&submitLock)
        submitTimesNs.removeAll()
        os_unfair_lock_unlock(&submitLock)
        forceNextKeyframe = true
    }

    private func recreateSessionLocked() {
        destroySessionLocked()

        let encoderSpec: [CFString: Any] = [
            kVTVideoEncoderSpecification_EnableHardwareAcceleratedVideoEncoder: kCFBooleanTrue as Any,
            kVTVideoEncoderSpecification_EnableLowLatencyRateControl: kCFBooleanTrue as Any
        ]

        let outputCallback: VTCompressionOutputCallback = { refcon, _, status, infoFlags, sampleBuffer in
            guard let refcon else { return }
            let encoder = Unmanaged<VideoToolboxEncoder>.fromOpaque(refcon).takeUnretainedValue()
            if infoFlags.contains(.frameDropped) {
                PipelineDiagnostics.shared.recordVTDropped()
                return
            }
            guard status == noErr, let sampleBuffer else { return }
            encoder.handleSampleBuffer(sampleBuffer)
        }

        let selfPtr = Unmanaged.passUnretained(self).toOpaque()
        var createdSession: VTCompressionSession?
        var status = VTCompressionSessionCreate(
            allocator: kCFAllocatorDefault,
            width: width,
            height: height,
            codecType: codec.cmCodecType,
            encoderSpecification: encoderSpec as CFDictionary,
            imageBufferAttributes: nil,
            compressedDataAllocator: nil,
            outputCallback: outputCallback,
            refcon: selfPtr,
            compressionSessionOut: &createdSession
        )

        if status != noErr || createdSession == nil {
            // Retry without low-latency rate control spec if unsupported.
            let fallbackSpec: [CFString: Any] = [
                kVTVideoEncoderSpecification_EnableHardwareAcceleratedVideoEncoder: kCFBooleanTrue as Any
            ]
            status = VTCompressionSessionCreate(
                allocator: kCFAllocatorDefault,
                width: width,
                height: height,
                codecType: codec.cmCodecType,
                encoderSpecification: fallbackSpec as CFDictionary,
                imageBufferAttributes: nil,
                compressedDataAllocator: nil,
                outputCallback: outputCallback,
                refcon: selfPtr,
                compressionSessionOut: &createdSession
            )
        }

        guard status == noErr, let session = createdSession else {
            print("[VideoToolbox] Failed to create \(codec.rawValue) session: \(status)")
            return
        }

        VTSessionSetProperty(session, key: kVTCompressionPropertyKey_RealTime, value: kCFBooleanTrue)
        VTSessionSetProperty(session, key: kVTCompressionPropertyKey_AllowFrameReordering, value: kCFBooleanFalse)
        VTSessionSetProperty(session, key: kVTCompressionPropertyKey_PrioritizeEncodingSpeedOverQuality, value: kCFBooleanTrue)
        VTSessionSetProperty(session, key: kVTCompressionPropertyKey_MaxFrameDelayCount, value: 0 as CFNumber)
        VTSessionSetProperty(session, key: kVTCompressionPropertyKey_ExpectedFrameRate, value: fps as CFNumber)
        VTSessionSetProperty(session, key: kVTCompressionPropertyKey_MaxKeyFrameInterval, value: (fps * 2) as CFNumber)
        VTSessionSetProperty(session, key: kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration, value: 2.0 as CFNumber)
        VTSessionSetProperty(session, key: kVTCompressionPropertyKey_AverageBitRate, value: bitrateBps as CFNumber)

        // Allow burst headroom (1.5x average) for crisp Figma pans and window drags.
        let byteLimit = Int(Double(bitrateBps / 8) * 1.5)
        let dataRateLimits: [CFNumber] = [byteLimit as CFNumber, 1.0 as CFNumber]
        VTSessionSetProperty(session, key: kVTCompressionPropertyKey_DataRateLimits, value: dataRateLimits as CFArray)

        let profile: CFString = (codec == .hevc) ? kVTProfileLevel_HEVC_Main_AutoLevel : kVTProfileLevel_H264_High_AutoLevel
        VTSessionSetProperty(session, key: kVTCompressionPropertyKey_ProfileLevel, value: profile)

        // Accurate Rec.709 color tagging for design tools (Figma / Illustrator / Photoshop / AE).
        VTSessionSetProperty(session, key: kVTCompressionPropertyKey_ColorPrimaries, value: kCVImageBufferColorPrimaries_ITU_R_709_2)
        VTSessionSetProperty(session, key: kVTCompressionPropertyKey_TransferFunction, value: kCVImageBufferTransferFunction_ITU_R_709_2)
        VTSessionSetProperty(session, key: kVTCompressionPropertyKey_YCbCrMatrix, value: kCVImageBufferYCbCrMatrix_ITU_R_709_2)

        VTCompressionSessionPrepareToEncodeFrames(session)
        self.session = session
        self.forceNextKeyframe = true

        let hwPtr = UnsafeMutablePointer<CFTypeRef?>.allocate(capacity: 1)
        hwPtr.initialize(to: nil)
        defer {
            hwPtr.deinitialize(count: 1)
            hwPtr.deallocate()
        }
        let hwStatus = VTSessionCopyProperty(
            session,
            key: kVTCompressionPropertyKey_UsingHardwareAcceleratedVideoEncoder,
            allocator: kCFAllocatorDefault,
            valueOut: hwPtr
        )
        let usingHW = (hwStatus == noErr && (hwPtr.pointee as? Bool) == true)
        print("[VideoToolbox] Ready: \(codec.rawValue.uppercased()) \(width)x\(height) @ \(fps) fps, \(bitrateBps / 1_000_000) Mbps, hwAccel=\(usingHW), dataRateLimit=\(byteLimit * 8 / 1_000_000) Mbps/1s, gop=\(fps * 2)")
    }

    private func handleSampleBuffer(_ sampleBuffer: CMSampleBuffer) {
        guard CMSampleBufferDataIsReady(sampleBuffer),
              let dataBuffer = CMSampleBufferGetDataBuffer(sampleBuffer),
              let formatDesc = CMSampleBufferGetFormatDescription(sampleBuffer) else {
            return
        }

        let isKeyframe: Bool = {
            guard let attachments = CMSampleBufferGetSampleAttachmentsArray(sampleBuffer, createIfNecessary: false) as? [[CFString: Any]],
                  let first = attachments.first else {
                return true
            }
            let notSync = (first[kCMSampleAttachmentKey_NotSync] as? Bool) ?? false
            return !notSync
        }()

        var annexB = Data()
        var nalHeaderLen: Int32 = 4

        if isKeyframe {
            var paramCount = 0
            if codec == .hevc {
                CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(
                    formatDesc,
                    parameterSetIndex: 0,
                    parameterSetPointerOut: nil,
                    parameterSetSizeOut: nil,
                    parameterSetCountOut: &paramCount,
                    nalUnitHeaderLengthOut: &nalHeaderLen
                )
                for idx in 0..<paramCount {
                    var ptr: UnsafePointer<UInt8>?
                    var size = 0
                    if CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(
                        formatDesc,
                        parameterSetIndex: idx,
                        parameterSetPointerOut: &ptr,
                        parameterSetSizeOut: &size,
                        parameterSetCountOut: nil,
                        nalUnitHeaderLengthOut: nil
                    ) == noErr, let ptr, size > 0 {
                        annexB.append(Self.startCode)
                        annexB.append(ptr, count: size)
                    }
                }
            } else {
                CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
                    formatDesc,
                    parameterSetIndex: 0,
                    parameterSetPointerOut: nil,
                    parameterSetSizeOut: nil,
                    parameterSetCountOut: &paramCount,
                    nalUnitHeaderLengthOut: &nalHeaderLen
                )
                for idx in 0..<paramCount {
                    var ptr: UnsafePointer<UInt8>?
                    var size = 0
                    if CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
                        formatDesc,
                        parameterSetIndex: idx,
                        parameterSetPointerOut: &ptr,
                        parameterSetSizeOut: &size,
                        parameterSetCountOut: nil,
                        nalUnitHeaderLengthOut: nil
                    ) == noErr, let ptr, size > 0 {
                        annexB.append(Self.startCode)
                        annexB.append(ptr, count: size)
                    }
                }
            }
        } else {
            if codec == .hevc {
                CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(
                    formatDesc, parameterSetIndex: 0, parameterSetPointerOut: nil, parameterSetSizeOut: nil,
                    parameterSetCountOut: nil, nalUnitHeaderLengthOut: &nalHeaderLen
                )
            } else {
                CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
                    formatDesc, parameterSetIndex: 0, parameterSetPointerOut: nil, parameterSetSizeOut: nil,
                    parameterSetCountOut: nil, nalUnitHeaderLengthOut: &nalHeaderLen
                )
            }
        }

        let headerSize = max(1, Int(nalHeaderLen))
        var totalLength = 0
        var lengthAtOffset = 0
        var dataPointer: UnsafeMutablePointer<CChar>?

        let blockStatus = CMBlockBufferGetDataPointer(
            dataBuffer,
            atOffset: 0,
            lengthAtOffsetOut: &lengthAtOffset,
            totalLengthOut: &totalLength,
            dataPointerOut: &dataPointer
        )

        var rawBytes: Data?
        let basePtr: UnsafePointer<UInt8>
        if blockStatus == kCMBlockBufferNoErr, lengthAtOffset == totalLength, let dataPointer {
            basePtr = UnsafeRawPointer(dataPointer).assumingMemoryBound(to: UInt8.self)
        } else {
            var copy = Data(count: totalLength)
            let copyStatus = copy.withUnsafeMutableBytes { rawBuf -> OSStatus in
                guard let dst = rawBuf.baseAddress else { return kCMBlockBufferBadPointerParameterErr }
                return CMBlockBufferCopyDataBytes(dataBuffer, atOffset: 0, dataLength: totalLength, destination: dst)
            }
            guard copyStatus == kCMBlockBufferNoErr else { return }
            rawBytes = copy
            basePtr = rawBytes!.withUnsafeBytes { $0.baseAddress!.assumingMemoryBound(to: UInt8.self) }
        }

        var offset = 0
        while offset + headerSize <= totalLength {
            var nalLen = 0
            for i in 0..<headerSize {
                nalLen = (nalLen << 8) | Int(basePtr[offset + i])
            }
            offset += headerSize
            guard nalLen > 0, offset + nalLen <= totalLength else { break }
            annexB.append(Self.startCode)
            annexB.append(basePtr.advanced(by: offset), count: nalLen)
            offset += nalLen
        }

        guard !annexB.isEmpty else { return }
        let pts = CMSampleBufferGetPresentationTimeStamp(sampleBuffer)
        let tsUs: UInt64
        let tsNs: Int64
        if pts.isValid && pts.isNumeric {
            let exactNs = pts.timescale == 1_000_000_000
                ? pts.value
                : pts.convertScale(1_000_000_000, method: .default).value
            tsNs = exactNs
            tsUs = UInt64(max(0, exactNs / 1000))
        } else {
            let up = ProcessInfo.processInfo.systemUptime
            tsUs = UInt64(up * 1_000_000.0)
            tsNs = Int64(up * 1_000_000_000.0)
        }

        let callbackNow = DispatchTime.now().uptimeNanoseconds
        var encodeMs = 0.0
        os_unfair_lock_lock(&submitLock)
        if let submitted = submitTimesNs.removeValue(forKey: tsNs), callbackNow >= submitted {
            encodeMs = Double(callbackNow - submitted) / 1_000_000.0
        }
        os_unfair_lock_unlock(&submitLock)
        PipelineDiagnostics.shared.recordEncoded(encodeMs: encodeMs)

        onEncodedFrame?(annexB, isKeyframe, tsUs)
    }

    deinit {
        if let session {
            VTCompressionSessionInvalidate(session)
        }
    }
}
