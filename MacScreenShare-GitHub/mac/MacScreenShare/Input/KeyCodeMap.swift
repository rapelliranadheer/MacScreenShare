import Foundation
import Carbon.HIToolbox

enum KeyCodeMap {
    static let map: [String: CGKeyCode] = [
        // Letters
        "KeyA": CGKeyCode(kVK_ANSI_A),
        "KeyB": CGKeyCode(kVK_ANSI_B),
        "KeyC": CGKeyCode(kVK_ANSI_C),
        "KeyD": CGKeyCode(kVK_ANSI_D),
        "KeyE": CGKeyCode(kVK_ANSI_E),
        "KeyF": CGKeyCode(kVK_ANSI_F),
        "KeyG": CGKeyCode(kVK_ANSI_G),
        "KeyH": CGKeyCode(kVK_ANSI_H),
        "KeyI": CGKeyCode(kVK_ANSI_I),
        "KeyJ": CGKeyCode(kVK_ANSI_J),
        "KeyK": CGKeyCode(kVK_ANSI_K),
        "KeyL": CGKeyCode(kVK_ANSI_L),
        "KeyM": CGKeyCode(kVK_ANSI_M),
        "KeyN": CGKeyCode(kVK_ANSI_N),
        "KeyO": CGKeyCode(kVK_ANSI_O),
        "KeyP": CGKeyCode(kVK_ANSI_P),
        "KeyQ": CGKeyCode(kVK_ANSI_Q),
        "KeyR": CGKeyCode(kVK_ANSI_R),
        "KeyS": CGKeyCode(kVK_ANSI_S),
        "KeyT": CGKeyCode(kVK_ANSI_T),
        "KeyU": CGKeyCode(kVK_ANSI_U),
        "KeyV": CGKeyCode(kVK_ANSI_V),
        "KeyW": CGKeyCode(kVK_ANSI_W),
        "KeyX": CGKeyCode(kVK_ANSI_X),
        "KeyY": CGKeyCode(kVK_ANSI_Y),
        "KeyZ": CGKeyCode(kVK_ANSI_Z),

        // Digits
        "Digit0": CGKeyCode(kVK_ANSI_0),
        "Digit1": CGKeyCode(kVK_ANSI_1),
        "Digit2": CGKeyCode(kVK_ANSI_2),
        "Digit3": CGKeyCode(kVK_ANSI_3),
        "Digit4": CGKeyCode(kVK_ANSI_4),
        "Digit5": CGKeyCode(kVK_ANSI_5),
        "Digit6": CGKeyCode(kVK_ANSI_6),
        "Digit7": CGKeyCode(kVK_ANSI_7),
        "Digit8": CGKeyCode(kVK_ANSI_8),
        "Digit9": CGKeyCode(kVK_ANSI_9),

        // Punctuation / Symbols
        "Minus": CGKeyCode(kVK_ANSI_Minus),
        "Equal": CGKeyCode(kVK_ANSI_Equal),
        "BracketLeft": CGKeyCode(kVK_ANSI_LeftBracket),
        "BracketRight": CGKeyCode(kVK_ANSI_RightBracket),
        "Backslash": CGKeyCode(kVK_ANSI_Backslash),
        "Semicolon": CGKeyCode(kVK_ANSI_Semicolon),
        "Quote": CGKeyCode(kVK_ANSI_Quote),
        "Backquote": CGKeyCode(kVK_ANSI_Grave),
        "Comma": CGKeyCode(kVK_ANSI_Comma),
        "Period": CGKeyCode(kVK_ANSI_Period),
        "Slash": CGKeyCode(kVK_ANSI_Slash),

        // Whitespace / Editing
        "Space": CGKeyCode(kVK_Space),
        "Enter": CGKeyCode(kVK_Return),
        "NumpadEnter": CGKeyCode(kVK_ANSI_KeypadEnter),
        "Tab": CGKeyCode(kVK_Tab),
        "Backspace": CGKeyCode(kVK_Delete),
        "Delete": CGKeyCode(kVK_ForwardDelete),
        "Escape": CGKeyCode(kVK_Escape),
        "CapsLock": CGKeyCode(kVK_CapsLock),

        // Arrows / Navigation
        "ArrowLeft": CGKeyCode(kVK_LeftArrow),
        "ArrowRight": CGKeyCode(kVK_RightArrow),
        "ArrowUp": CGKeyCode(kVK_UpArrow),
        "ArrowDown": CGKeyCode(kVK_DownArrow),
        "Home": CGKeyCode(kVK_Home),
        "End": CGKeyCode(kVK_End),
        "PageUp": CGKeyCode(kVK_PageUp),
        "PageDown": CGKeyCode(kVK_PageDown),

        // Modifiers
        "ShiftLeft": CGKeyCode(kVK_Shift),
        "ShiftRight": CGKeyCode(kVK_RightShift),
        "ControlLeft": CGKeyCode(kVK_Control),
        "ControlRight": CGKeyCode(kVK_RightControl),
        "AltLeft": CGKeyCode(kVK_Option),
        "AltRight": CGKeyCode(kVK_RightOption),
        "MetaLeft": CGKeyCode(kVK_Command),
        "MetaRight": CGKeyCode(kVK_RightCommand),

        // Function Keys
        "F1": CGKeyCode(kVK_F1),
        "F2": CGKeyCode(kVK_F2),
        "F3": CGKeyCode(kVK_F3),
        "F4": CGKeyCode(kVK_F4),
        "F5": CGKeyCode(kVK_F5),
        "F6": CGKeyCode(kVK_F6),
        "F7": CGKeyCode(kVK_F7),
        "F8": CGKeyCode(kVK_F8),
        "F9": CGKeyCode(kVK_F9),
        "F10": CGKeyCode(kVK_F10),
        "F11": CGKeyCode(kVK_F11),
        "F12": CGKeyCode(kVK_F12),

        // Numpad
        "Numpad0": CGKeyCode(kVK_ANSI_Keypad0),
        "Numpad1": CGKeyCode(kVK_ANSI_Keypad1),
        "Numpad2": CGKeyCode(kVK_ANSI_Keypad2),
        "Numpad3": CGKeyCode(kVK_ANSI_Keypad3),
        "Numpad4": CGKeyCode(kVK_ANSI_Keypad4),
        "Numpad5": CGKeyCode(kVK_ANSI_Keypad5),
        "Numpad6": CGKeyCode(kVK_ANSI_Keypad6),
        "Numpad7": CGKeyCode(kVK_ANSI_Keypad7),
        "Numpad8": CGKeyCode(kVK_ANSI_Keypad8),
        "Numpad9": CGKeyCode(kVK_ANSI_Keypad9),
        "NumpadDecimal": CGKeyCode(kVK_ANSI_KeypadDecimal),
        "NumpadAdd": CGKeyCode(kVK_ANSI_KeypadPlus),
        "NumpadSubtract": CGKeyCode(kVK_ANSI_KeypadMinus),
        "NumpadMultiply": CGKeyCode(kVK_ANSI_KeypadMultiply),
        "NumpadDivide": CGKeyCode(kVK_ANSI_KeypadDivide),
        "NumLock": CGKeyCode(kVK_ANSI_KeypadClear)
    ]

    static func modifierKeyCode(for code: String, mapCtrlToCmd: Bool, mapAltToOption: Bool) -> CGKeyCode? {
        switch code {
        case "ControlLeft":
            return CGKeyCode(mapCtrlToCmd ? kVK_Command : kVK_Control)
        case "ControlRight":
            return CGKeyCode(mapCtrlToCmd ? kVK_RightCommand : kVK_RightControl)
        case "AltLeft":
            return CGKeyCode(mapAltToOption ? kVK_Option : kVK_Option)
        case "AltRight":
            return CGKeyCode(mapAltToOption ? kVK_RightOption : kVK_RightOption)
        case "MetaLeft":
            return CGKeyCode(mapCtrlToCmd ? kVK_Control : kVK_Command)
        case "MetaRight":
            return CGKeyCode(mapCtrlToCmd ? kVK_RightControl : kVK_RightCommand)
        case "ShiftLeft":
            return CGKeyCode(kVK_Shift)
        case "ShiftRight":
            return CGKeyCode(kVK_RightShift)
        default:
            return map[code]
        }
    }
}
