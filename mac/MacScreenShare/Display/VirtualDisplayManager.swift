import Foundation
import CoreGraphics
import IOKit.pwr_mgt

enum DisplayPreset: String, CaseIterable, Identifiable {
    case matched1536 = "matched_1536"
    case fitMac1440 = "fit_mac_1440"
    case native1080 = "native_1080"
    case fast720 = "fast_720"

    var id: String { rawValue }

    var label: String {
        switch self {
        case .matched1536: return "1536×864 HiDPI (Match Mac & Win 125%)"
        case .fitMac1440:  return "1440×810 HiDPI (Fits MacBook)"
        case .native1080:  return "1920×1080 Native (Max Space)"
        case .fast720:     return "1280×720 HiDPI (Lowest Latency)"
        }
    }

    var logicalWidth: Int {
        switch self {
        case .matched1536: return 1536
        case .fitMac1440:  return 1440
        case .native1080:  return 1920
        case .fast720:     return 1280
        }
    }

    var logicalHeight: Int {
        switch self {
        case .matched1536: return 864
        case .fitMac1440:  return 810
        case .native1080:  return 1080
        case .fast720:     return 720
        }
    }

    var hiDPI: Bool {
        switch self {
        case .native1080: return false
        case .matched1536, .fitMac1440, .fast720: return true
        }
    }

    /// Output stream pixels sent to Windows (kept 1080p for crisp 1:1 on the Windows panel except 720p mode).
    var streamWidth: Int {
        switch self {
        case .fast720: return 1280
        case .matched1536, .fitMac1440, .native1080: return 1920
        }
    }

    var streamHeight: Int {
        switch self {
        case .fast720: return 720
        case .matched1536, .fitMac1440, .native1080: return 1080
        }
    }
}

final class VirtualDisplayManager {
    private var virtualDisplay: CGVirtualDisplay?
    private var sleepAssertionID: IOPMAssertionID = 0
    private var hasSleepAssertion = false

    private(set) var displayID: CGDirectDisplayID?
    private(set) var width: Int = 1536
    private(set) var height: Int = 864
    private(set) var refreshRate: Double = 60.0

    var isActive: Bool {
        virtualDisplay != nil && displayID != nil
    }

    var onTerminated: (() -> Void)?

    @discardableResult
    func create(preset: DisplayPreset, refreshRate: Double = 60.0) -> CGDirectDisplayID? {
        create(
            width: preset.logicalWidth,
            height: preset.logicalHeight,
            hiDPI: preset.hiDPI,
            refreshRate: refreshRate
        )
    }

    @discardableResult
    func create(width: Int = 1536, height: Int = 864, hiDPI: Bool = true, refreshRate: Double = 60.0) -> CGDirectDisplayID? {
        destroy()

        self.width = width
        self.height = height
        self.refreshRate = refreshRate

        let descriptor = CGVirtualDisplayDescriptor()
        descriptor.setDispatchQueue(DispatchQueue.main)
        descriptor.name = "Windows Extended Display"
        descriptor.maxPixelsWide = UInt32(max(width * (hiDPI ? 2 : 1), 3840))
        descriptor.maxPixelsHigh = UInt32(max(height * (hiDPI ? 2 : 1), 2160))
        // Physical size for a 16-inch 16:9 laptop panel (354 x 199 mm).
        descriptor.sizeInMillimeters = CGSize(width: 354, height: 199)
        descriptor.vendorID = 0x5A17
        descriptor.productID = 0x1080
        descriptor.serialNum = 0x0002
        descriptor.terminationHandler = { [weak self] _, _ in
            DispatchQueue.main.async {
                self?.displayID = nil
                self?.virtualDisplay = nil
                self?.releaseSleepAssertion()
                self?.onTerminated?()
            }
        }

        guard let display = CGVirtualDisplay(descriptor: descriptor) else {
            return nil
        }

        let settings = CGVirtualDisplaySettings()
        settings.hiDPI = hiDPI ? 1 : 0
        settings.modes = [
            CGVirtualDisplayMode(width: UInt(width), height: UInt(height), refreshRate: refreshRate),
            CGVirtualDisplayMode(width: 1920, height: 1080, refreshRate: refreshRate),
            CGVirtualDisplayMode(width: 1536, height: 864, refreshRate: refreshRate),
            CGVirtualDisplayMode(width: 1440, height: 810, refreshRate: refreshRate),
            CGVirtualDisplayMode(width: 1280, height: 720, refreshRate: refreshRate)
        ]

        guard display.apply(settings) else {
            return nil
        }

        self.virtualDisplay = display
        self.displayID = display.displayID
        acquireSleepAssertion()
        return display.displayID
    }

    func destroy() {
        releaseSleepAssertion()
        displayID = nil
        virtualDisplay = nil
    }

    func bounds() -> CGRect {
        guard let displayID else { return .zero }
        return CGDisplayBounds(displayID)
    }

    private func acquireSleepAssertion() {
        guard !hasSleepAssertion else { return }
        let reason = "MacScreenShare active extended display session" as CFString
        var assertionID: IOPMAssertionID = 0
        let result = IOPMAssertionCreateWithName(
            kIOPMAssertionTypePreventUserIdleDisplaySleep as CFString,
            IOPMAssertionLevel(kIOPMAssertionLevelOn),
            reason,
            &assertionID
        )
        if result == kIOReturnSuccess {
            sleepAssertionID = assertionID
            hasSleepAssertion = true
        }
    }

    private func releaseSleepAssertion() {
        guard hasSleepAssertion else { return }
        IOPMAssertionRelease(sleepAssertionID)
        hasSleepAssertion = false
        sleepAssertionID = 0
    }

    deinit {
        destroy()
    }
}
