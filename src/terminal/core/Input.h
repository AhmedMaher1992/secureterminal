#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "terminal/core/Modes.h"

namespace st::term {

enum class Key : std::uint8_t {
    Character,  // printable; KeyEvent::ch holds the code point
    Enter, Backspace, Tab, BackTab, Escape,
    Up, Down, Left, Right, Home, End, PageUp, PageDown, Insert, Delete,
    F1, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12,
    F13, F14, F15, F16, F17, F18, F19, F20,
    Keypad0, Keypad1, Keypad2, Keypad3, Keypad4, Keypad5, Keypad6, Keypad7, Keypad8, Keypad9,
    KeypadEnter, KeypadPlus, KeypadMinus, KeypadMultiply, KeypadDivide, KeypadDecimal,
};

namespace mod {
inline constexpr std::uint8_t Shift = 1;
inline constexpr std::uint8_t Alt = 2;
inline constexpr std::uint8_t Ctrl = 4;
inline constexpr std::uint8_t Meta = 8;
}  // namespace mod

struct KeyEvent {
    Key key = Key::Character;
    std::uint8_t modifiers = 0;
    char32_t ch = 0;
};

// The subset of terminal state that changes how input is encoded.
struct InputModes {
    bool appCursorKeys = false;
    bool appKeypad = false;
    bool newLine = false;
    bool bracketedPaste = false;
    bool focusReporting = false;
    MouseTracking mouse = MouseTracking::None;
    bool mouseSgr = false;
};

// Converts a key press into the byte sequence a terminal application expects.
// Returns an empty string for keys with no encoding.
[[nodiscard]] std::string encodeKey(const KeyEvent& event, const InputModes& modes);

// Wraps pasted text for the application. Line endings become CR; in bracketed
// mode the text is framed by ESC[200~ ... ESC[201~ and any embedded end marker
// is removed so pasted text cannot escape the bracket.
[[nodiscard]] std::string encodePaste(std::string_view text, bool bracketed);

[[nodiscard]] std::string encodeFocus(bool focused, const InputModes& modes);

enum class MouseAction : std::uint8_t { Press, Release, Motion, WheelUp, WheelDown };

struct MouseEvent {
    MouseAction action = MouseAction::Press;
    int button = 0;  // 0 left, 1 middle, 2 right; ignored for wheel; -1 none (motion only)
    std::uint8_t modifiers = 0;
    int col = 0;     // 0-based cell
    int row = 0;
};

// Encodes a mouse event according to the active tracking level and format.
// Returns an empty string when the event is not reported at that level.
[[nodiscard]] std::string encodeMouse(const MouseEvent& event, const InputModes& modes);

}  // namespace st::term
