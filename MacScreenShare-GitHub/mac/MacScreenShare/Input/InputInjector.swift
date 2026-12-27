import Foundation
import AppKit
import CoreGraphics
import ApplicationServices

final class InputInjector {
    private let queue = DispatchQueue(label: "com.local.MacScreenShare.input", qos: .userInteractive)
    private let eventSource = CGEventSource(stateID: .hidSystemState)

    private var pressedButtons = Set<Int>()
    private var currentModifierFlags: CGEventFlags = []
    private var lastMousePoint: CGPoint = .zero
    private var lastClickTime: TimeInterval = 0
    private var lastClickButton: Int = -1
    private var lastClickPoint: CGPoint = .zero
    private var clickCount: Int64 = 1

    var mapCtrlToCmd: Bool = true
    var mapAltToOption: Bool = true
    var scrollMultiplier: Double = 1.6
    var onRequestKeyframe: (() -> Void)?

    static func isAccessibilityTrusted(prompt: Bool = false) -> Bool {
        if prompt {
            let options = [kAXTrustedCheckOptionPrompt.takeUnretainedValue() as String: true] as CFDictionary
            return AXIsProcessTrustedWithOptions(options)
        }
        return AXIsProcessTrusted()
    }

    func handleJSON(_ data: Data, displayBoundsProvider: @escaping () -> CGRect) {
        queue.async { [weak self] in
            guard let self else { return }
            let startNs = DispatchTime.now().uptimeNanoseconds
            defer {
                let elapsedMs = Double(DispatchTime.now().uptimeNanoseconds - startNs) / 1_000_000.0
                PipelineDiagnostics.shared.recordInputApplied(applyMs: elapsedMs)
            }
            guard let json = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
                  let type = json["t"] as? String else {
                return
            }

            let bounds = displayBoundsProvider()
            guard bounds.width > 0 && bounds.height > 0 else { return }

            switch type {
            case "mm":
                guard let x = Self.doubleValue(json["x"]),
                      let y = Self.doubleValue(json["y"]) else { return }
                self.postMouseMove(point: self.mapPoint(x: x, y: y, bounds: bounds))

            case "md":
                guard let b = Self.intValue(json["b"]),
                      let x = Self.doubleValue(json["x"]),
                      let y = Self.doubleValue(json["y"]) else { return }
                self.postMouseButton(button: b, isDown: true, point: self.mapPoint(x: x, y: y, bounds: bounds))

            case "mu":
                guard let b = Self.intValue(json["b"]),
                      let x = Self.doubleValue(json["x"]),
                      let y = Self.doubleValue(json["y"]) else { return }
                self.postMouseButton(button: b, isDown: false, point: self.mapPoint(x: x, y: y, bounds: bounds))

            case "wh":
                let dx = Self.doubleValue(json["dx"]) ?? 0
                let dy = Self.doubleValue(json["dy"]) ?? 0
                self.postScroll(dx: dx, dy: dy)

            case "kd":
                guard let code = json["code"] as? String else { return }
                let mods = json["mods"] as? [String: Any]
                self.postKey(code: code, isDown: true, mods: mods)

            case "ku":
                guard let code = json["code"] as? String else { return }
                let mods = json["mods"] as? [String: Any]
                self.postKey(code: code, isDown: false, mods: mods)

            case "ctrl":
                if let action = json["action"] as? String {
                    if action == "request_keyframe" {
                        self.onRequestKeyframe?()
                    } else if action == "release_all" {
                        self.releaseAllOnQueue()
                    }
                }

            default:
                break
            }
        }
    }

    func releaseAll() {
        queue.async { [weak self] in
            self?.releaseAllOnQueue()
        }
    }

    private func releaseAllOnQueue() {
        for btn in Array(pressedButtons) {
            postMouseButton(button: btn, isDown: false, point: lastMousePoint)
        }
        pressedButtons.removeAll()
        currentModifierFlags = []
    }

    private func mapPoint(x: Double, y: Double, bounds: CGRect) -> CGPoint {
        let clampedX = min(max(x, 0.0), 1.0)
        let clampedY = min(max(y, 0.0), 1.0)
        return CGPoint(
            x: bounds.origin.x + clampedX * bounds.width,
            y: bounds.origin.y + clampedY * bounds.height
        )
    }

    private func postMouseMove(point: CGPoint) {
        lastMousePoint = point
        let mouseType: CGEventType
        let button: CGMouseButton

        if pressedButtons.contains(0) {
            mouseType = .leftMouseDragged
            button = .left
        } else if pressedButtons.contains(2) {
            mouseType = .rightMouseDragged
            button = .right
        } else if pressedButtons.contains(1) {
            mouseType = .otherMouseDragged
            button = .center
        } else {
            mouseType = .mouseMoved
            button = .left
        }

        if let event = CGEvent(mouseEventSource: eventSource, mouseType: mouseType, mouseCursorPosition: point, mouseButton: button) {
            if !currentModifierFlags.isEmpty {
                event.flags = currentModifierFlags
            }
            event.post(tap: .cghidEventTap)
        }
    }

    private func postMouseButton(button rawButton: Int, isDown: Bool, point: CGPoint) {
        lastMousePoint = point
        // DOM button mapping: 0 = left, 1 = middle, 2 = right
        let (eventType, cgButton): (CGEventType, CGMouseButton)
        switch rawButton {
        case 0:
            eventType = isDown ? .leftMouseDown : .leftMouseUp
            cgButton = .left
        case 1:
            eventType = isDown ? .otherMouseDown : .otherMouseUp
            cgButton = .center
        case 2:
            eventType = isDown ? .rightMouseDown : .rightMouseUp
            cgButton = .right
        default:
            return
        }

        if isDown {
            pressedButtons.insert(rawButton)
            let now = ProcessInfo.processInfo.systemUptime
            let dx = point.x - lastClickPoint.x
            let dy = point.y - lastClickPoint.y
            let distance = hypot(dx, dy)
            if rawButton == lastClickButton && (now - lastClickTime) <= NSEvent.doubleClickInterval && distance <= 6.0 {
                clickCount = min(clickCount + 1, 3)
            } else {
                clickCount = 1
            }
            lastClickTime = now
            lastClickButton = rawButton
            lastClickPoint = point
        } else {
            pressedButtons.remove(rawButton)
        }

        if let event = CGEvent(mouseEventSource: eventSource, mouseType: eventType, mouseCursorPosition: point, mouseButton: cgButton) {
            event.setIntegerValueField(.mouseEventClickState, value: clickCount)
            if !currentModifierFlags.isEmpty {
                event.flags = currentModifierFlags
            }
            event.post(tap: .cghidEventTap)
        }
    }

    private func postScroll(dx: Double, dy: Double) {
        let scaledX = -dx * scrollMultiplier
        let scaledY = -dy * scrollMultiplier
        let clampedX = Int32(max(-1200.0, min(1200.0, scaledX.rounded())))
        let clampedY = Int32(max(-1200.0, min(1200.0, scaledY.rounded())))
        guard clampedX != 0 || clampedY != 0 else { return }

        if let event = CGEvent(
            scrollWheelEvent2Source: eventSource,
            units: .pixel,
            wheelCount: 2,
            wheel1: clampedY,
            wheel2: clampedX,
            wheel3: 0
        ) {
            event.setIntegerValueField(.scrollWheelEventIsContinuous, value: 1)
            event.post(tap: .cghidEventTap)
        }
    }

    private func postKey(code: String, isDown: Bool, mods: [String: Any]?) {
        guard let keyCode = KeyCodeMap.modifierKeyCode(
            for: code,
            mapCtrlToCmd: mapCtrlToCmd,
            mapAltToOption: mapAltToOption
        ) else {
            return
        }

        let isStandaloneModifier = [
            "ShiftLeft", "ShiftRight", "ControlLeft", "ControlRight",
            "AltLeft", "AltRight", "MetaLeft", "MetaRight"
        ].contains(code)

        guard let event = CGEvent(keyboardEventSource: eventSource, virtualKey: keyCode, keyDown: isDown) else {
            return
        }

        var flags: CGEventFlags = []
        if let mods {
            let ctrl = (mods["ctrl"] as? Bool) ?? false
            let shift = (mods["shift"] as? Bool) ?? false
            let alt = (mods["alt"] as? Bool) ?? false
            let meta = (mods["meta"] as? Bool) ?? false

            if shift { flags.insert(.maskShift) }
            if mapCtrlToCmd {
                if ctrl { flags.insert(.maskCommand) }
                if meta { flags.insert(.maskControl) }
            } else {
                if ctrl { flags.insert(.maskControl) }
                if meta { flags.insert(.maskCommand) }
            }
            if alt && mapAltToOption {
                flags.insert(.maskAlternate)
            }
        }

        currentModifierFlags = flags
        if isStandaloneModifier {
            event.type = .flagsChanged
        }
        event.flags = flags
        event.post(tap: .cghidEventTap)
    }

    private static func doubleValue(_ any: Any?) -> Double? {
        if let d = any as? Double { return d }
        if let n = any as? NSNumber { return n.doubleValue }
        return nil
    }

    private static func intValue(_ any: Any?) -> Int? {
        if let i = any as? Int { return i }
        if let n = any as? NSNumber { return n.intValue }
        return nil
    }
}
