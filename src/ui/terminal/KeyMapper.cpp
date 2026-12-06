#include "ui/terminal/KeyMapper.h"

#include <QString>
#include <optional>

namespace st::ui {

using st::term::Key;

namespace {

std::optional<Key> specialKey(int qtKey, bool keypad) {
    switch (qtKey) {
        case Qt::Key_Return: return Key::Enter;
        case Qt::Key_Enter: return keypad ? Key::KeypadEnter : Key::Enter;
        case Qt::Key_Backspace: return Key::Backspace;
        case Qt::Key_Tab: return Key::Tab;
        case Qt::Key_Backtab: return Key::BackTab;
        case Qt::Key_Escape: return Key::Escape;
        case Qt::Key_Up: return Key::Up;
        case Qt::Key_Down: return Key::Down;
        case Qt::Key_Left: return Key::Left;
        case Qt::Key_Right: return Key::Right;
        case Qt::Key_Home: return Key::Home;
        case Qt::Key_End: return Key::End;
        case Qt::Key_PageUp: return Key::PageUp;
        case Qt::Key_PageDown: return Key::PageDown;
        case Qt::Key_Insert: return Key::Insert;
        case Qt::Key_Delete: return Key::Delete;
        default: break;
    }
    if (qtKey >= Qt::Key_F1 && qtKey <= Qt::Key_F20) {
        return static_cast<Key>(static_cast<int>(Key::F1) + (qtKey - Qt::Key_F1));
    }
    if (keypad) {
        if (qtKey >= Qt::Key_0 && qtKey <= Qt::Key_9) {
            return static_cast<Key>(static_cast<int>(Key::Keypad0) + (qtKey - Qt::Key_0));
        }
        switch (qtKey) {
            case Qt::Key_Plus: return Key::KeypadPlus;
            case Qt::Key_Minus: return Key::KeypadMinus;
            case Qt::Key_Asterisk: return Key::KeypadMultiply;
            case Qt::Key_Slash: return Key::KeypadDivide;
            case Qt::Key_Period:
            case Qt::Key_Comma: return Key::KeypadDecimal;
            default: break;
        }
    }
    return std::nullopt;
}

// Base character for Ctrl/Alt chords, independent of the text Qt composed.
char32_t chordCharacter(const QKeyEvent& event) {
    const int k = event.key();
    if (k >= Qt::Key_A && k <= Qt::Key_Z) {
        const char32_t lower = U'a' + static_cast<char32_t>(k - Qt::Key_A);
        return (event.modifiers() & Qt::ShiftModifier) != 0 && (event.modifiers() & Qt::ControlModifier) == 0
                   ? lower - U'a' + U'A'
                   : lower;
    }
    if (k >= Qt::Key_0 && k <= Qt::Key_9) {
        return U'0' + static_cast<char32_t>(k - Qt::Key_0);
    }
    switch (k) {
        case Qt::Key_Space: return U' ';
        case Qt::Key_BracketLeft: return U'[';
        case Qt::Key_BracketRight: return U']';
        case Qt::Key_Backslash: return U'\\';
        case Qt::Key_AsciiCircum: return U'^';
        case Qt::Key_Underscore: return U'_';
        case Qt::Key_Slash: return U'/';
        case Qt::Key_Question: return U'?';
        case Qt::Key_At: return U'@';
        default: break;
    }
    const QString text = event.text();
    if (!text.isEmpty() && text.at(0).unicode() >= 0x20) {
        return text.at(0).unicode();
    }
    return 0;
}

}  // namespace

std::uint8_t toModifiers(Qt::KeyboardModifiers m) noexcept {
    std::uint8_t out = 0;
    if ((m & Qt::ShiftModifier) != 0) {
        out |= st::term::mod::Shift;
    }
    if ((m & Qt::AltModifier) != 0) {
        out |= st::term::mod::Alt;
    }
    if ((m & Qt::ControlModifier) != 0) {
        out |= st::term::mod::Ctrl;
    }
    if ((m & Qt::MetaModifier) != 0) {
        out |= st::term::mod::Meta;
    }
    return out;
}

std::string encodeQtKey(const QKeyEvent& event, const st::term::InputModes& modes) {
    const Qt::KeyboardModifiers qm = event.modifiers();
    const bool keypad = (qm & Qt::KeypadModifier) != 0;
    std::uint8_t mods = toModifiers(qm);

    if (const auto special = specialKey(event.key(), keypad)) {
        st::term::KeyEvent e;
        e.key = *special;
        // Shift is already expressed by BackTab.
        e.modifiers = *special == Key::BackTab ? static_cast<std::uint8_t>(mods & ~st::term::mod::Shift) : mods;
        return st::term::encodeKey(e, modes);
    }

    const QString text = event.text();
    const bool printable = !text.isEmpty() && text.at(0).unicode() >= 0x20 && text.at(0).unicode() != 0x7F;

    // AltGr is reported as Ctrl+Alt on Windows: when it produced text, send the text as typed.
    const bool altGr = (qm & Qt::ControlModifier) != 0 && (qm & Qt::AltModifier) != 0 && printable;
    if (altGr) {
        return text.toStdString();
    }

    if ((mods & (st::term::mod::Ctrl | st::term::mod::Alt)) != 0) {
        const char32_t ch = chordCharacter(event);
        if (ch == 0) {
            return {};
        }
        st::term::KeyEvent e;
        e.key = Key::Character;
        e.ch = ch;
        e.modifiers = static_cast<std::uint8_t>(mods & (st::term::mod::Ctrl | st::term::mod::Alt));
        return st::term::encodeKey(e, modes);
    }

    if (printable) {
        return text.toStdString();
    }
    return {};
}

}  // namespace st::ui
