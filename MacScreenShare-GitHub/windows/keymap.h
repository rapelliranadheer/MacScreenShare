#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cstdio>
#include <string>

namespace keymap {

struct Modifiers {
    bool ctrl = false;
    bool shift = false;
    bool alt = false;
    bool meta = false;
};

// Maps Windows Virtual-Key + scan code + extended flag to DOM KeyboardEvent.code
inline const char* vkToDomCode(UINT vk, UINT scanCode, bool isExtended) {
    // Handle Pause / Break special case
    if (vk == VK_PAUSE) return "Pause";
    if (vk == VK_SNAPSHOT) return "PrintScreen";

    // Handle left/right modifiers explicitly
    switch (vk) {
        case VK_SHIFT: {
            UINT mapped = MapVirtualKeyW(scanCode, MAPVK_VSC_TO_VK_EX);
            return (mapped == VK_RSHIFT) ? "ShiftRight" : "ShiftLeft";
        }
        case VK_LSHIFT:   return "ShiftLeft";
        case VK_RSHIFT:   return "ShiftRight";
        case VK_CONTROL:  return isExtended ? "ControlRight" : "ControlLeft";
        case VK_LCONTROL: return "ControlLeft";
        case VK_RCONTROL: return "ControlRight";
        case VK_MENU:     return isExtended ? "AltRight" : "AltLeft";
        case VK_LMENU:    return "AltLeft";
        case VK_RMENU:    return "AltRight";
        case VK_LWIN:     return "MetaLeft";
        case VK_RWIN:     return "MetaRight";
        case VK_APPS:     return "ContextMenu";
    }

    // Letters A-Z
    if (vk >= 'A' && vk <= 'Z') {
        static const char* letters[26] = {
            "KeyA","KeyB","KeyC","KeyD","KeyE","KeyF","KeyG","KeyH","KeyI","KeyJ",
            "KeyK","KeyL","KeyM","KeyN","KeyO","KeyP","KeyQ","KeyR","KeyS","KeyT",
            "KeyU","KeyV","KeyW","KeyX","KeyY","KeyZ"
        };
        return letters[vk - 'A'];
    }

    // Top row digits 0-9
    if (vk >= '0' && vk <= '9') {
        static const char* digits[10] = {
            "Digit0","Digit1","Digit2","Digit3","Digit4",
            "Digit5","Digit6","Digit7","Digit8","Digit9"
        };
        return digits[vk - '0'];
    }

    // Function keys F1-F24
    if (vk >= VK_F1 && vk <= VK_F24) {
        static const char* fkeys[24] = {
            "F1","F2","F3","F4","F5","F6","F7","F8","F9","F10","F11","F12",
            "F13","F14","F15","F16","F17","F18","F19","F20","F21","F22","F23","F24"
        };
        return fkeys[vk - VK_F1];
    }

    // Numpad
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) {
        static const char* np[10] = {
            "Numpad0","Numpad1","Numpad2","Numpad3","Numpad4",
            "Numpad5","Numpad6","Numpad7","Numpad8","Numpad9"
        };
        return np[vk - VK_NUMPAD0];
    }

    switch (vk) {
        case VK_RETURN:    return isExtended ? "NumpadEnter" : "Enter";
        case VK_SPACE:     return "Space";
        case VK_TAB:       return "Tab";
        case VK_BACK:      return "Backspace";
        case VK_ESCAPE:    return "Escape";
        case VK_CAPITAL:   return "CapsLock";
        case VK_NUMLOCK:   return "NumLock";
        case VK_SCROLL:    return "ScrollLock";

        // Navigation (distinguish extended arrow/nav cluster from numpad when NumLock is off)
        case VK_LEFT:      return isExtended ? "ArrowLeft"  : "Numpad4";
        case VK_RIGHT:     return isExtended ? "ArrowRight" : "Numpad6";
        case VK_UP:        return isExtended ? "ArrowUp"    : "Numpad8";
        case VK_DOWN:      return isExtended ? "ArrowDown"  : "Numpad2";
        case VK_HOME:      return isExtended ? "Home"       : "Numpad7";
        case VK_END:       return isExtended ? "End"        : "Numpad1";
        case VK_PRIOR:     return isExtended ? "PageUp"     : "Numpad9";
        case VK_NEXT:      return isExtended ? "PageDown"   : "Numpad3";
        case VK_INSERT:    return isExtended ? "Insert"     : "Numpad0";
        case VK_DELETE:    return isExtended ? "Delete"     : "NumpadDecimal";
        case VK_CLEAR:     return "Numpad5";

        // Numpad operators
        case VK_MULTIPLY:  return "NumpadMultiply";
        case VK_ADD:       return "NumpadAdd";
        case VK_SUBTRACT:  return "NumpadSubtract";
        case VK_DECIMAL:   return "NumpadDecimal";
        case VK_DIVIDE:    return "NumpadDivide";

        // OEM punctuation (US layout DOM codes)
        case VK_OEM_1:      return "Semicolon";
        case VK_OEM_PLUS:   return "Equal";
        case VK_OEM_COMMA:  return "Comma";
        case VK_OEM_MINUS:  return "Minus";
        case VK_OEM_PERIOD: return "Period";
        case VK_OEM_2:      return "Slash";
        case VK_OEM_3:      return "Backquote";
        case VK_OEM_4:      return "BracketLeft";
        case VK_OEM_5:      return "Backslash";
        case VK_OEM_6:      return "BracketRight";
        case VK_OEM_7:      return "Quote";
        case VK_OEM_102:    return "IntlBackslash";
    }

    // Fallback by hardware scan code (set 1)
    switch (scanCode & 0x7F) {
        case 0x01: return "Escape";
        case 0x0E: return "Backspace";
        case 0x0F: return "Tab";
        case 0x1C: return isExtended ? "NumpadEnter" : "Enter";
        case 0x29: return "Backquote";
        case 0x2B: return "Backslash";
        case 0x39: return "Space";
        default:   return nullptr;
    }
}

inline Modifiers queryCurrentModifiers() {
    Modifiers m;
    m.ctrl  = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    m.shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    m.alt   = (GetKeyState(VK_MENU) & 0x8000) != 0;
    m.meta  = ((GetKeyState(VK_LWIN) & 0x8000) != 0) || ((GetKeyState(VK_RWIN) & 0x8000) != 0);
    return m;
}

} // namespace keymap
