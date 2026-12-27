import Foundation
import CoreGraphics
import CoreMedia
import CoreVideo
import AudioToolbox
import ScreenCaptureKit

enum ScreenCaptureError: LocalizedError {
    case displayNotFound(CGDirectDisplayID)
    case permissionDenied

    var errorDescription: String? {
        switch self {
        case .displayNotFound(let id):
            return "Virtual display \(id) did not appear in ScreenCaptureKit."
        case .permissionDenied:
            return "Screen Recording permission is required. Enable it in System Settings → Privacy & Security → Screen Recording."
        }
    }
}

final class ScreenCaptureManager: NSObject, SCStreamOutput, SCStreamDelegate {
    private var stream: SCStream?
    private let sampleQueue = DispatchQueue(label: "com.local.MacScreenShare.capture", qos: .userInteractive)
    private let audioQueue = DispatchQueue(label: "com.local.MacScreenShare.audio", qos: .userInteractive)

    var onFrame: ((CVPixelBuffer, Int64) -> Void)?
    /// Emits interleaved 48 kHz, 16-bit signed little-endian stereo PCM chunks + timestampUs.
    var onAudioPCM: ((Data, UInt64) -> Void)?
    var onError: ((Error) -> Void)?
    private(set) var isCapturing = false

    func start(
        displayID: CGDirectDisplayID,
        width: Int = 1920,
        height: Int = 1080,
        fps: Int = 60,
        showsCursor: Bool = true,
        capturesAudio: Bool = false
    ) async throws {
        await stop()

        print("[Capture] Starting capture for displayID=\(displayID) (\(width)x\(height)@\(fps)) audio=\(capturesAudio) preflightScreenAccess=\(CGPreflightScreenCaptureAccess())")

        // Virtual displays can take a short moment to appear in WindowServer/ScreenCaptureKit.
        // Calling SCShareableContent directly lets macOS enforce/prompt Screen Recording accurately
        // and avoids false negatives from CGPreflightScreenCaptureAccess().
        var targetDisplay: SCDisplay?
        var lastListError: Error?
        for attempt in 1...20 {
            do {
                let content = try await SCShareableContent.excludingDesktopWindows(false, onScreenWindowsOnly: false)
                if let found = content.displays.first(where: { $0.displayID == displayID }) {
                    targetDisplay = found
                    print("[Capture] Found virtual displayID=\(displayID) on attempt \(attempt)")
                    break
                }
                let seenIDs = content.displays.map(\.displayID)
                if attempt == 1 || attempt % 5 == 0 {
                    print("[Capture] Attempt \(attempt): displayID=\(displayID) not yet visible (seen: \(seenIDs))")
                }
            } catch {
                lastListError = error
                print("[Capture] SCShareableContent failed: \(error.localizedDescription)")
                throw error
            }
            try await Task.sleep(nanoseconds: 200_000_000)
        }

        guard let display = targetDisplay else {
            if let lastListError { throw lastListError }
            throw ScreenCaptureError.displayNotFound(displayID)
        }

        let filter = SCContentFilter(display: display, excludingWindows: [])
        let config = SCStreamConfiguration()
        config.width = width
        config.height = height
        config.minimumFrameInterval = CMTime(value: 1, timescale: CMTimeScale(max(1, fps)))
        config.pixelFormat = kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange
        config.showsCursor = showsCursor
        config.queueDepth = 2
        config.scalesToFit = true
        config.captureResolution = .best

        if capturesAudio {
            config.capturesAudio = true
            config.sampleRate = 48000
            config.channelCount = 2
            config.excludesCurrentProcessAudio = true
        }

        let stream = SCStream(filter: filter, configuration: config, delegate: self)
        try stream.addStreamOutput(self, type: .screen, sampleHandlerQueue: sampleQueue)
        if capturesAudio {
            try stream.addStreamOutput(self, type: .audio, sampleHandlerQueue: audioQueue)
        }
        try await stream.startCapture()
        print("[Capture] SCStream started successfully for displayID=\(displayID)")

        self.stream = stream
        self.isCapturing = true
    }

    func stop() async {
        guard let stream else {
            isCapturing = false
            return
        }
        self.stream = nil
        self.isCapturing = false
        try? await stream.stopCapture()
    }

    func stream(_ stream: SCStream, didOutputSampleBuffer sampleBuffer: CMSampleBuffer, of type: SCStreamOutputType) {
        guard sampleBuffer.isValid else { return }

        if type == .audio {
            handleAudioSampleBuffer(sampleBuffer)
            return
        }

        guard type == .screen else { return }

        guard
            let attachments = CMSampleBufferGetSampleAttachmentsArray(sampleBuffer, createIfNecessary: false) as? [[SCStreamFrameInfo: Any]],
            let statusRaw = attachments.first?[.status] as? Int,
            let status = SCFrameStatus(rawValue: statusRaw),
            status == .complete
        else {
            return
        }

        guard let pixelBuffer = CMSampleBufferGetImageBuffer(sampleBuffer) else { return }

        let pts = CMSampleBufferGetPresentationTimeStamp(sampleBuffer)
        let timeNs: Int64
        if pts.isValid && pts.isNumeric {
            timeNs = Int64(CMTimeGetSeconds(pts) * 1_000_000_000.0)
        } else {
            timeNs = Int64(ProcessInfo.processInfo.systemUptime * 1_000_000_000.0)
        }

        PipelineDiagnostics.shared.recordCaptured()
        onFrame?(pixelBuffer, timeNs)
    }

    func stream(_ stream: SCStream, didStopWithError error: Error) {
        isCapturing = false
        onError?(error)
    }

    /// Converts ScreenCaptureKit audio (typically non-interleaved Float32 stereo 48 kHz)
    /// into interleaved Int16 LE stereo PCM ready for Windows WASAPI playback.
    private func handleAudioSampleBuffer(_ sampleBuffer: CMSampleBuffer) {
        guard let onAudioPCM,
              let formatDesc = CMSampleBufferGetFormatDescription(sampleBuffer),
              let asbdPtr = CMAudioFormatDescriptionGetStreamBasicDescription(formatDesc) else {
            return
        }

        let asbd = asbdPtr.pointee
        let frameCount = CMSampleBufferGetNumSamples(sampleBuffer)
        guard frameCount > 0,
              asbd.mFormatID == kAudioFormatLinearPCM else {
            return
        }

        let isFloat = (asbd.mFormatFlags & kAudioFormatFlagIsFloat) != 0
        let isNonInterleaved = (asbd.mFormatFlags & kAudioFormatFlagIsNonInterleaved) != 0
        let channels = max(1, Int(asbd.mChannelsPerFrame))

        var bufferListSize = 0
        var blockBuffer: CMBlockBuffer?
        let neededStatus = CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(
            sampleBuffer,
            bufferListSizeNeededOut: &bufferListSize,
            bufferListOut: nil,
            bufferListSize: 0,
            blockBufferAllocator: kCFAllocatorDefault,
            blockBufferMemoryAllocator: kCFAllocatorDefault,
            flags: 0,
            blockBufferOut: nil
        )
        guard neededStatus == noErr, bufferListSize > 0 else { return }

        let rawListPtr = UnsafeMutableRawPointer.allocate(byteCount: bufferListSize, alignment: MemoryLayout<AudioBufferList>.alignment)
        defer { rawListPtr.deallocate() }
        let ablPtr = rawListPtr.assumingMemoryBound(to: AudioBufferList.self)

        let getStatus = CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(
            sampleBuffer,
            bufferListSizeNeededOut: nil,
            bufferListOut: ablPtr,
            bufferListSize: bufferListSize,
            blockBufferAllocator: kCFAllocatorDefault,
            blockBufferMemoryAllocator: kCFAllocatorDefault,
            flags: kCMSampleBufferFlag_AudioBufferList_Assure16ByteAlignment,
            blockBufferOut: &blockBuffer
        )
        guard getStatus == noErr else { return }

        let buffers = UnsafeMutableAudioBufferListPointer(ablPtr)
        guard !buffers.isEmpty else { return }

        var pcm = Data(count: frameCount * 2 * MemoryLayout<Int16>.size)
        pcm.withUnsafeMutableBytes { outRaw in
            let out = outRaw.bindMemory(to: Int16.self)

            if isFloat && asbd.mBitsPerChannel == 32 {
                if isNonInterleaved {
                    guard let left = buffers[0].mData?.assumingMemoryBound(to: Float.self) else { return }
                    let right = (buffers.count > 1 ? buffers[1].mData?.assumingMemoryBound(to: Float.self) : nil) ?? left
                    for i in 0..<frameCount {
                        let l = max(-1.0, min(1.0, left[i]))
                        let r = max(-1.0, min(1.0, right[i]))
                        out[i * 2] = Int16(l * 32767.0).littleEndian
                        out[i * 2 + 1] = Int16(r * 32767.0).littleEndian
                    }
                } else {
                    guard let interleaved = buffers[0].mData?.assumingMemoryBound(to: Float.self) else { return }
                    for i in 0..<frameCount {
                        let l = max(-1.0, min(1.0, interleaved[i * channels]))
                        let r = max(-1.0, min(1.0, channels > 1 ? interleaved[i * channels + 1] : interleaved[i * channels]))
                        out[i * 2] = Int16(l * 32767.0).littleEndian
                        out[i * 2 + 1] = Int16(r * 32767.0).littleEndian
                    }
                }
            } else if !isFloat && asbd.mBitsPerChannel == 16 {
                if isNonInterleaved {
                    guard let left = buffers[0].mData?.assumingMemoryBound(to: Int16.self) else { return }
                    let right = (buffers.count > 1 ? buffers[1].mData?.assumingMemoryBound(to: Int16.self) : nil) ?? left
                    for i in 0..<frameCount {
                        out[i * 2] = left[i].littleEndian
                        out[i * 2 + 1] = right[i].littleEndian
                    }
                } else {
                    guard let interleaved = buffers[0].mData?.assumingMemoryBound(to: Int16.self) else { return }
                    for i in 0..<frameCount {
                        let l = interleaved[i * channels]
                        let r = channels > 1 ? interleaved[i * channels + 1] : l
                        out[i * 2] = l.littleEndian
                        out[i * 2 + 1] = r.littleEndian
                    }
                }
            }
        }

        let pts = CMSampleBufferGetPresentationTimeStamp(sampleBuffer)
        let tsUs: UInt64
        if pts.isValid && pts.isNumeric {
            tsUs = UInt64(max(0.0, CMTimeGetSeconds(pts) * 1_000_000.0))
        } else {
            tsUs = UInt64(ProcessInfo.processInfo.systemUptime * 1_000_000.0)
        }

        onAudioPCM(pcm, tsUs)
    }
}
