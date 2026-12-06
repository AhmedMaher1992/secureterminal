#include "terminal/core/Input.h"

#include <array>

#include "terminal/core/Unicode.h"

namespace st::term {

namespace {

int modifierParam(std::uint8_t m) noexcept {
    return 1 + ((m & mod::Shift) ? 1 : 0) + ((m & mod::Alt) ? 2 : 0) + ((m & mod::Ctrl) ? 4 : 0) +
           ((m & mod::Meta) ? 8 : 0);
}

// ESC [ A / ESC O A, or ESC [ 1 ; m A with modifiers.
std::string cursorSeq(char final, std::uint8_t m, bool application) {
    if (m != 0) {
        return "\x1b[1;" + std::to_string(modifierParam(m)) + final;
    }
    return std::string(application ? "\x1bO" : "\x1b[") + final;
}

std::string tildeSeq(int code, std::uint8_t m) {
    std::string s = "\x1b[" + std::to_string(code);
    if (m != 0) {
        s += ";" + std::to_string(modifierParam(m));
    }
    s += '~';
    return s;
}

std::string ss3Function(char final, std::uint8_t m) {
    if (m != 0) {
        return "\x1b[1;" + std::to_string(modifierParam(m)) + final;
    }
    return std::string("\x1bO") + final;
}

std::string keypadSeq(Key key, const InputModes& modes) {
    struct Entry {
        Key key;
        char app;
        char plain;
    };
    static constexpr std::array<Entry, 16> table{{
        {Key::Keypad0, 'p', '0'}, {Key::Keypad1, 'q', '1'}, {Key::Keypad2, 'r', '2'},
        {Key::Keypad3, 's', '3'}, {Key::Keypad4, 't', '4'}, {Key::Keypad5, 'u', '5'},
        {Key::Keypad6, 'v', '6'}, {Key::Keypad7, 'w', '7'}, {Key::Keypad8, 'x', '8'},
        {Key::Keypad9, 'y', '9'}, {Key::KeypadEnter, 'M', '\r'}, {Key::KeypadPlus, 'k', '+'},
        {Key::KeypadMinus, 'm', '-'}, {Key::KeypadMultiply, 'j', '*'},
        {Key::KeypadDivide, 'o', '/'}, {Key::KeypadDecimal, 'n', '.'},
    }};
    for (const Entry& e : table) {
        if (e.key == key) {
            if (modes.appKeypad) {
                return std::string("\x1bO") + e.app;
            }
            if (key == Key::KeypadEnter && modes.newLine) {
                return "\r\n";
            }
            return std::string(1, e.plain);
        }
    }
    return {};
}

std::string encodeCharacter(const KeyEvent& event) {
    char32_t ch = event.ch;
    if (ch == 0) {
        return {};
    }
    std::string out;
    if ((event.modifiers & mod::Ctrl) != 0) {
        if (ch >= U'a' && ch <= U'z') {
            ch = ch - U'a' + 1;
        } else if (ch >= U'A' && ch <= U'Z') {
            ch = ch - U'A' + 1;
        } else if (ch == U' ' || ch == U'@' || ch == U'2') {
            ch = 0;
        } else if (ch >= U'[' && ch <= U'_') {
            ch = ch - U'@';
        } else if (ch == U'?') {
            ch = 0x7F;
        } else if (ch >= U'3' && ch <= U'7') {
            ch = ch - U'3' + 0x1B;
        } else if (ch == U'8') {
            ch = 0x7F;
        } else if (ch == U'/') {
            ch = 0x1F;
        }
    }
    if ((event.modifiers & mod::Alt) != 0) {
        out.push_back('\x1b');
    }
    appendUtf8(out, ch);
    return out;
}

}  // namespace

std::string encodeKey(const KeyEvent& event, const InputModes& modes) {
    const std::uint8_t m = event.modifiers;
    const std::string altPrefix = (m & mod::Alt) ? "\x1b" : "";
    switch (event.key) {
        case Key::Character: return encodeCharacter(event);
        case Key::Enter: return altPrefix + (modes.newLine ? "\r\n" : "\r");
        case Key::Backspace: return altPrefix + (((m & mod::Ctrl) != 0) ? "\x08" : "\x7f");
        case Key::Tab: return altPrefix + "\t";
        case Key::BackTab: return "\x1b[Z";
        case Key::Escape: return altPrefix + "\x1b";
        case Key::Up: return cursorSeq('A', m, modes.appCursorKeys);
        case Key::Down: return cursorSeq('B', m, modes.appCursorKeys);
        case Key::Right: return cursorSeq('C', m, modes.appCursorKeys);
        case Key::Left: return cursorSeq('D', m, modes.appCursorKeys);
        case Key::Home: return cursorSeq('H', m, modes.appCursorKeys);
        case Key::End: return cursorSeq('F', m, modes.appCursorKeys);
        case Key::Insert: return tildeSeq(2, m);
        case Key::Delete: return tildeSeq(3, m);
        case Key::PageUp: return tildeSeq(5, m);
        case Key::PageDown: return tildeSeq(6, m);
        case Key::F1: return ss3Function('P', m);
        case Key::F2: return ss3Function('Q', m);
        case Key::F3: return ss3Function('R', m);
        case Key::F4: return ss3Function('S', m);
        case Key::F5: return tildeSeq(15, m);
        case Key::F6: return tildeSeq(17, m);
        case Key::F7: return tildeSeq(18, m);
        case Key::F8: return tildeSeq(19, m);
        case Key::F9: return tildeSeq(20, m);
        case Key::F10: return tildeSeq(21, m);
        case Key::F11: return tildeSeq(23, m);
        case Key::F12: return tildeSeq(24, m);
        case Key::F13: return tildeSeq(25, m);
        case Key::F14: return tildeSeq(26, m);
        case Key::F15: return tildeSeq(28, m);
        case Key::F16: return tildeSeq(29, m);
        case Key::F17: return tildeSeq(31, m);
        case Key::F18: return tildeSeq(32, m);
        case Key::F19: return tildeSeq(33, m);
        case Key::F20: return tildeSeq(34, m);
        default: return keypadSeq(event.key, modes);
    }
}

std::string encodePaste(std::string_view text, bool bracketed) {
    std::string out;
    out.reserve(text.size() + 16);
    if (bracketed) {
        out += "\x1b[200~";
    }
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '\r') {
            out.push_back('\r');
            if (i + 1 < text.size() && text[i + 1] == '\n') {
                ++i;
            }
        } else if (c == '\n') {
            out.push_back('\r');
        } else {
            out.push_back(c);
        }
    }
    if (bracketed) {
        constexpr std::string_view endMarker = "\x1b[201~";
        for (std::size_t pos = out.find(endMarker, 6); pos != std::string::npos;
             pos = out.find(endMarker, 6)) {
            out.erase(pos, endMarker.size());
        }
        out += endMarker;
    }
    return out;
}

std::string encodeFocus(bool focused, const InputModes& modes) {
    if (!modes.focusReporting) {
        return {};
    }
    return focused ? "\x1b[I" : "\x1b[O";
}

std::string encodeMouse(const MouseEvent& event, const InputModes& modes) {
    if (modes.mouse == MouseTracking::None) {
        return {};
    }
    const bool wheel = event.action == MouseAction::WheelUp || event.action == MouseAction::WheelDown;
    const bool motion = event.action == MouseAction::Motion;
    const bool release = event.action == MouseAction::Release;

    if (modes.mouse == MouseTracking::X10 && (motion || release)) {
        return {};
    }
    if (motion) {
        if (modes.mouse == MouseTracking::Normal) {
            return {};
        }
        if (modes.mouse == MouseTracking::Button && event.button < 0) {
            return {};
        }
    }

    int code = 0;
    if (wheel) {
        code = event.action == MouseAction::WheelUp ? 64 : 65;
    } else {
        code = event.button < 0 ? 3 : (event.button & 3);
        if (release && !modes.mouseSgr) {
            code = 3;
        }
    }
    if (modes.mouse != MouseTracking::X10) {
        if ((event.modifiers & mod::Shift) != 0) {
            code += 4;
        }
        if ((event.modifiers & (mod::Alt | mod::Meta)) != 0) {
            code += 8;
        }
        if ((event.modifiers & mod::Ctrl) != 0) {
            code += 16;
        }
    }
    if (motion) {
        code += 32;
    }

    if (modes.mouseSgr) {
        return "\x1b[<" + std::to_string(code) + ";" + std::to_string(event.col + 1) + ";" +
               std::to_string(event.row + 1) + (release ? 'm' : 'M');
    }
    constexpr int kMaxLegacy = 223;
    if (event.col > kMaxLegacy - 1 || event.row > kMaxLegacy - 1) {
        return {};
    }
    std::string out = "\x1b[M";
    out.push_back(static_cast<char>(code + 32));
    out.push_back(static_cast<char>(event.col + 33));
    out.push_back(static_cast<char>(event.row + 33));
    return out;
}

}  // namespace st::term
