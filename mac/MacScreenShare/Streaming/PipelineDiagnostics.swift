import Foundation

/// Lightweight thread-safe per-second diagnostics for the native low-latency pipeline.
/// Uses an unfair lock (nanosecond overhead) and prints once per second only while active.
final class PipelineDiagnostics {
    static let shared = PipelineDiagnostics()

    private var lock = os_unfair_lock_s()
    private var timer: DispatchSourceTimer?
    private var isActive = false

    // Counters reset each second
    private var capturedCount = 0
    private var encodedCount = 0
    private var vtDroppedCount = 0
    private var sentCount = 0
    private var keyframeSentCount = 0
    private var droppedBackpressureCount = 0
    private var sentBytes: UInt64 = 0
    private var maxFrameBytes = 0
    private var lastSentTimeNs: UInt64 = 0
    private var maxSendGapNs: UInt64 = 0
    private var encodeSamplesMs: [Double] = []
    private var inputRxCount = 0
    private var inputApplyTotalMs = 0.0
    private var inputApplyMaxMs = 0.0
    private var currentPendingFrames = 0
    private var currentWaitingForIDR = false

    // Context (read-only metadata for display)
    private var targetFps = 120
    private var targetMbps = 50
    private var codecLabel = "HEVC"

    private init() {}

    func setConfig(codec: String, fps: Int, targetMbps: Int) {
        os_unfair_lock_lock(&lock)
        self.codecLabel = codec.uppercased()
        self.targetFps = fps
        self.targetMbps = targetMbps
        os_unfair_lock_unlock(&lock)
    }

    func start() {
        os_unfair_lock_lock(&lock)
        guard !isActive else {
            os_unfair_lock_unlock(&lock)
            return
        }
        isActive = true
        resetLocked()
        os_unfair_lock_unlock(&lock)

        let t = DispatchSource.makeTimerSource(queue: DispatchQueue(label: "com.local.MacScreenShare.stats", qos: .utility))
        t.schedule(deadline: .now() + 1.0, repeating: 1.0)
        t.setEventHandler { [weak self] in
            self?.flushAndPrint()
        }
        t.resume()
        timer = t
    }

    func stop() {
        os_unfair_lock_lock(&lock)
        isActive = false
        resetLocked()
        os_unfair_lock_unlock(&lock)

        timer?.cancel()
        timer = nil
    }

    func recordCaptured() {
        os_unfair_lock_lock(&lock)
        if isActive { capturedCount += 1 }
        os_unfair_lock_unlock(&lock)
    }

    func recordVTDropped() {
        os_unfair_lock_lock(&lock)
        if isActive { vtDroppedCount += 1 }
        os_unfair_lock_unlock(&lock)
    }

    func recordEncoded(encodeMs: Double) {
        os_unfair_lock_lock(&lock)
        if isActive {
            encodedCount += 1
            if encodeSamplesMs.count < 240 {
                encodeSamplesMs.append(encodeMs)
            }
        }
        os_unfair_lock_unlock(&lock)
    }

    func recordSent(bytes: Int, isKeyframe: Bool, pendingFrames: Int) {
        let now = DispatchTime.now().uptimeNanoseconds
        os_unfair_lock_lock(&lock)
        if isActive {
            sentCount += 1
            if isKeyframe { keyframeSentCount += 1 }
            sentBytes += UInt64(bytes)
            if bytes > maxFrameBytes { maxFrameBytes = bytes }
            if lastSentTimeNs > 0 && now > lastSentTimeNs {
                let gap = now - lastSentTimeNs
                if gap > maxSendGapNs { maxSendGapNs = gap }
            }
            lastSentTimeNs = now
            currentPendingFrames = pendingFrames
        }
        os_unfair_lock_unlock(&lock)
    }

    func recordDroppedBackpressure(pendingFrames: Int, waitingForIDR: Bool) {
        os_unfair_lock_lock(&lock)
        if isActive {
            droppedBackpressureCount += 1
            currentPendingFrames = pendingFrames
            currentWaitingForIDR = waitingForIDR
        }
        os_unfair_lock_unlock(&lock)
    }

    func updateBackpressureState(pendingFrames: Int, waitingForIDR: Bool) {
        os_unfair_lock_lock(&lock)
        if isActive {
            currentPendingFrames = pendingFrames
            currentWaitingForIDR = waitingForIDR
        }
        os_unfair_lock_unlock(&lock)
    }

    func recordInputApplied(applyMs: Double) {
        os_unfair_lock_lock(&lock)
        if isActive {
            inputRxCount += 1
            inputApplyTotalMs += applyMs
            if applyMs > inputApplyMaxMs { inputApplyMaxMs = applyMs }
        }
        os_unfair_lock_unlock(&lock)
    }

    private func resetLocked() {
        capturedCount = 0
        encodedCount = 0
        vtDroppedCount = 0
        sentCount = 0
        keyframeSentCount = 0
        droppedBackpressureCount = 0
        sentBytes = 0
        maxFrameBytes = 0
        lastSentTimeNs = 0
        maxSendGapNs = 0
        encodeSamplesMs.removeAll(keepingCapacity: true)
        inputRxCount = 0
        inputApplyTotalMs = 0.0
        inputApplyMaxMs = 0.0
    }

    private func flushAndPrint() {
        os_unfair_lock_lock(&lock)
        guard isActive else {
            os_unfair_lock_unlock(&lock)
            return
        }
        let cap = capturedCount
        let enc = encodedCount
        let vtDrop = vtDroppedCount
        let sent = sentCount
        let keys = keyframeSentCount
        let bpDrop = droppedBackpressureCount
        let bytes = sentBytes
        let maxBytes = maxFrameBytes
        let maxGapMs = Double(maxSendGapNs) / 1_000_000.0
        let samples = encodeSamplesMs
        let inRx = inputRxCount
        let inTotalMs = inputApplyTotalMs
        let inMaxMs = inputApplyMaxMs
        let pend = currentPendingFrames
        let waitIDR = currentWaitingForIDR
        let codec = codecLabel
        let tFps = targetFps
        let tMbps = targetMbps

        // Preserve lastSentTimeNs across second boundaries for accurate gap measurement
        let savedLastSent = lastSentTimeNs
        resetLocked()
        lastSentTimeNs = savedLastSent
        os_unfair_lock_unlock(&lock)

        let actualMbps = Double(bytes * 8) / 1_000_000.0
        let avgKB = sent > 0 ? (Double(bytes) / Double(sent) / 1024.0) : 0.0
        let maxKB = Double(maxBytes) / 1024.0

        var encAvg = 0.0
        var encP95 = 0.0
        if !samples.isEmpty {
            encAvg = samples.reduce(0.0, +) / Double(samples.count)
            let sorted = samples.sorted()
            let idx = min(sorted.count - 1, Int(Double(sorted.count - 1) * 0.95))
            encP95 = sorted[idx]
        }

        let inAvgMs = inRx > 0 ? (inTotalMs / Double(inRx)) : 0.0

        let line = String(
            format: "[Stats %@/%dfps] cap=%d enc=%d(vtDrop=%d) sent=%d(key=%d) bpDrop=%d | %.1f/%d Mbps | avg=%.0fKB max=%.0fKB | maxGap=%.1fms | enc=%.2fms(p95=%.2fms) | in=%d/s apply=%.2fms(max=%.2fms) | pend=%d waitIDR=%@",
            codec, tFps, cap, enc, vtDrop, sent, keys, bpDrop,
            actualMbps, tMbps, avgKB, maxKB, maxGapMs,
            encAvg, encP95, inRx, inAvgMs, inMaxMs,
            pend, waitIDR ? "Y" : "N"
        )
        print(line)
    }
}
