#include <algorithm>
#include <string>

#include "terminal/core/Terminal.h"

namespace st::term {

namespace {

std::uint8_t clampByte(int v) noexcept { return static_cast<std::uint8_t>(std::clamp(v, 0, 255)); }

// Parses the arguments of SGR 38/48 starting at index i (the 38/48 itself).
// Advances i to the last consumed parameter. Returns false for malformed input.
bool parseExtendedColor(const CsiParams& p, int& i, Color& out) {
    if (p.colonAt(i + 1)) {
        int sub[8];
        int n = 0;
        int j = i + 1;
        while (j < p.count && p.colonAt(j)) {
            if (n < 8) {
                sub[n++] = std::max(p.values[j], 0);
            }
            ++j;
        }
        i = j - 1;
        if (n >= 2 && sub[0] == 5) {
            out = indexedColor(clampByte(sub[1]));
            return true;
        }
        if (sub[0] == 2) {
            if (n >= 5) {
                out = rgbColor(clampByte(sub[2]), clampByte(sub[3]), clampByte(sub[4]));
                return true;
            }
            if (n == 4) {
                out = rgbColor(clampByte(sub[1]), clampByte(sub[2]), clampByte(sub[3]));
                return true;
            }
        }
        return false;
    }
    const int kind = p.get(i + 1, -1);
    if (kind == 5 && i + 2 < p.count) {
        out = indexedColor(clampByte(p.get(i + 2, 0)));
        i += 2;
        return true;
    }
    if (kind == 2 && i + 4 < p.count) {
        out = rgbColor(clampByte(p.get(i + 2, 0)), clampByte(p.get(i + 3, 0)),
                       clampByte(p.get(i + 4, 0)));
        i += 4;
        return true;
    }
    i = p.count;  // swallow the malformed remainder
    return false;
}

}  // namespace

void Terminal::applySgr(const CsiParams& p) {
    if (p.count == 0) {
        m_pen = Style{};
        return;
    }
    auto setAttr = [this](std::uint16_t a, bool on) {
        m_pen.attrs = on ? static_cast<std::uint16_t>(m_pen.attrs | a)
                         : static_cast<std::uint16_t>(m_pen.attrs & ~a);
    };
    for (int i = 0; i < p.count; ++i) {
        if (p.colonAt(i)) {
            continue;  // stray sub-parameter
        }
        const int v = std::max(p.values[i], 0);
        switch (v) {
            case 0: m_pen = Style{}; break;
            case 1: setAttr(attr::Bold, true); break;
            case 2: setAttr(attr::Dim, true); break;
            case 3: setAttr(attr::Italic, true); break;
            case 4: {
                bool on = true;
                if (p.colonAt(i + 1)) {
                    on = std::max(p.values[i + 1], 0) != 0;
                    while (i + 1 < p.count && p.colonAt(i + 1)) {
                        ++i;
                    }
                }
                setAttr(attr::Underline, on);
                break;
            }
            case 5:
            case 6: setAttr(attr::Blink, true); break;
            case 7: setAttr(attr::Inverse, true); break;
            case 8: setAttr(attr::Hidden, true); break;
            case 9: setAttr(attr::Strike, true); break;
            case 21: setAttr(attr::Underline, true); break;
            case 22:
                setAttr(attr::Bold, false);
                setAttr(attr::Dim, false);
                break;
            case 23: setAttr(attr::Italic, false); break;
            case 24: setAttr(attr::Underline, false); break;
            case 25: setAttr(attr::Blink, false); break;
            case 27: setAttr(attr::Inverse, false); break;
            case 28: setAttr(attr::Hidden, false); break;
            case 29: setAttr(attr::Strike, false); break;
            case 38:
            case 48: {
                Color c = kDefaultColor;
                if (parseExtendedColor(p, i, c)) {
                    (v == 38 ? m_pen.fg : m_pen.bg) = c;
                }
                break;
            }
            case 39: m_pen.fg = kDefaultColor; break;
            case 49: m_pen.bg = kDefaultColor; break;
            default:
                if (v >= 30 && v <= 37) {
                    m_pen.fg = indexedColor(static_cast<std::uint8_t>(v - 30));
                } else if (v >= 40 && v <= 47) {
                    m_pen.bg = indexedColor(static_cast<std::uint8_t>(v - 40));
                } else if (v >= 90 && v <= 97) {
                    m_pen.fg = indexedColor(static_cast<std::uint8_t>(v - 90 + 8));
                } else if (v >= 100 && v <= 107) {
                    m_pen.bg = indexedColor(static_cast<std::uint8_t>(v - 100 + 8));
                }
                break;
        }
    }
}

void Terminal::eraseInLine(int how) {
    const Cell blank = blankCell();
    switch (how) {
        case 0: m_screen->eraseCells(m_cursor.row, m_cursor.col, m_cols, blank); break;
        case 1: m_screen->eraseCells(m_cursor.row, 0, m_cursor.col + 1, blank); break;
        case 2: m_screen->eraseCells(m_cursor.row, 0, m_cols, blank); break;
        default: break;
    }
}

void Terminal::eraseInDisplay(int how) {
    const Cell blank = blankCell();
    switch (how) {
        case 0:
            m_screen->eraseCells(m_cursor.row, m_cursor.col, m_cols, blank);
            for (int r = m_cursor.row + 1; r < m_rows; ++r) {
                m_screen->eraseCells(r, 0, m_cols, blank);
            }
            break;
        case 1:
            for (int r = 0; r < m_cursor.row; ++r) {
                m_screen->eraseCells(r, 0, m_cols, blank);
            }
            m_screen->eraseCells(m_cursor.row, 0, m_cursor.col + 1, blank);
            break;
        case 2:
            for (int r = 0; r < m_rows; ++r) {
                m_screen->eraseCells(r, 0, m_cols, blank);
            }
            break;
        case 3:
            clearScrollback();
            break;
        default: break;
    }
}

void Terminal::setCursorStyle(int style) {
    switch (style) {
        case 0: m_cursor.shape = m_defaultCursorShape; m_cursor.blinking = m_defaultCursorBlink; break;  // the profile's style
        case 1: m_cursor.shape = CursorShape::Block; m_cursor.blinking = true; break;
        case 2: m_cursor.shape = CursorShape::Block; m_cursor.blinking = false; break;
        case 3: m_cursor.shape = CursorShape::Underline; m_cursor.blinking = true; break;
        case 4: m_cursor.shape = CursorShape::Underline; m_cursor.blinking = false; break;
        case 5: m_cursor.shape = CursorShape::Bar; m_cursor.blinking = true; break;
        case 6: m_cursor.shape = CursorShape::Bar; m_cursor.blinking = false; break;
        default: return;
    }
    m_modes.set(Mode::CursorBlink, m_cursor.blinking);
}

void Terminal::onModeChanged(Mode m, bool enable) {
    switch (m) {
        case Mode::Origin: moveTo(minRow(), 0); break;
        case Mode::CursorVisible: m_cursor.visible = enable; break;
        case Mode::CursorBlink: m_cursor.blinking = enable; break;
        case Mode::AutoWrap:
            if (!enable) {
                m_cursor.pendingWrap = false;
            }
            break;
        case Mode::ReverseVideo: m_allDirty = true; break;
        default: break;
    }
}

void Terminal::setMode(int number, bool isPrivate, bool enable) {
    if (isPrivate) {
        switch (number) {
            case 47: switchScreen(enable, false, false); return;
            case 1047:
                if (!enable && alternateScreenActive()) {
                    m_alt.clearAll(Cell{});
                }
                switchScreen(enable, false, false);
                return;
            case 1048:
                if (enable) {
                    saveCursor();
                } else {
                    restoreCursor();
                }
                return;
            case 1049: switchScreen(enable, true, true); return;
            default: break;
        }
    }
    for (const ModeDef& def : kModeTable) {
        if (def.number == number && def.isPrivate == isPrivate) {
            m_modes.set(def.mode, enable);
            onModeChanged(def.mode, enable);
            return;
        }
    }
}

void Terminal::csiModes(const CsiParams& p, bool enable) {
    const bool priv = p.prefix == '?';
    for (int i = 0; i < p.count; ++i) {
        if (p.values[i] >= 0) {
            setMode(p.values[i], priv, enable);
        }
    }
}

void Terminal::csiRequestMode(const CsiParams& p) {
    const bool priv = p.prefix == '?';
    const int number = p.get(0, 0);
    int state = 0;  // 0 = not recognized
    if (priv && (number == 47 || number == 1047)) {
        state = alternateScreenActive() ? 1 : 2;
    } else {
        for (const ModeDef& def : kModeTable) {
            if (def.number == number && def.isPrivate == priv) {
                state = mode(def.mode) ? 1 : 2;
                break;
            }
        }
    }
    sendOutput(std::string("\x1b[") + (priv ? "?" : "") + std::to_string(number) + ";" +
         std::to_string(state) + "$y");
}

void Terminal::csiDeviceStatus(const CsiParams& p) {
    const int what = p.get(0, 0);
    if (what == 5) {
        sendOutput("\x1b[0n");
    } else if (what == 6) {
        const int row = m_cursor.row - (mode(Mode::Origin) ? m_screen->scrollTop() : 0) + 1;
        sendOutput(std::string("\x1b[") + (p.prefix == '?' ? "?" : "") + std::to_string(row) + ";" +
             std::to_string(m_cursor.col + 1) + "R");
    }
}

void Terminal::csiDeviceAttributes(const CsiParams& p) {
    if (p.get(0, 0) != 0) {
        return;
    }
    if (p.prefix == '>') {
        sendOutput("\x1b[>1;10;0c");
    } else if (p.prefix == 0) {
        sendOutput("\x1b[?62;22c");
    }
}

void Terminal::csiCursor(const CsiParams& p, char f) {
    const int n = p.getNonZero(0, 1);
    switch (f) {
        case 'A': {
            const int limit = m_cursor.row >= m_screen->scrollTop() ? m_screen->scrollTop() : 0;
            moveTo(std::max(m_cursor.row - n, limit), m_cursor.col);
            break;
        }
        case 'B':
        case 'e': {
            const int limit =
                m_cursor.row <= m_screen->scrollBottom() ? m_screen->scrollBottom() : m_rows - 1;
            moveTo(std::min(m_cursor.row + n, limit), m_cursor.col);
            break;
        }
        case 'C':
        case 'a': moveTo(m_cursor.row, m_cursor.col + n); break;
        case 'D': moveTo(m_cursor.row, m_cursor.col - n); break;
        case 'E': {
            const int limit =
                m_cursor.row <= m_screen->scrollBottom() ? m_screen->scrollBottom() : m_rows - 1;
            moveTo(std::min(m_cursor.row + n, limit), 0);
            break;
        }
        case 'F': {
            const int limit = m_cursor.row >= m_screen->scrollTop() ? m_screen->scrollTop() : 0;
            moveTo(std::max(m_cursor.row - n, limit), 0);
            break;
        }
        case 'G':
        case '`': moveTo(m_cursor.row, n - 1); break;
        case 'd': moveTo(std::clamp(minRow() + n - 1, minRow(), maxRow()), m_cursor.col); break;
        case 'H':
        case 'f': {
            const int row = std::clamp(minRow() + p.getNonZero(0, 1) - 1, minRow(), maxRow());
            moveTo(row, p.getNonZero(1, 1) - 1);
            break;
        }
        case 'I': horizontalTab(n); break;
        case 'Z': backTab(n); break;
        default: break;
    }
}

void Terminal::csiErase(const CsiParams& p, char f) {
    if (f == 'J') {
        eraseInDisplay(p.get(0, 0));
    } else if (f == 'K') {
        eraseInLine(p.get(0, 0));
    } else if (f == 'X') {
        const int n = p.getNonZero(0, 1);
        m_screen->eraseCells(m_cursor.row, m_cursor.col, m_cursor.col + n, blankCell());
    }
}

void Terminal::csiEditing(const CsiParams& p, char f) {
    const int n = p.getNonZero(0, 1);
    switch (f) {
        case '@': m_screen->insertCells(m_cursor.row, m_cursor.col, n, blankCell()); break;
        case 'P': m_screen->deleteCells(m_cursor.row, m_cursor.col, n, blankCell()); break;
        case 'L':
            if (m_cursor.row >= m_screen->scrollTop() && m_cursor.row <= m_screen->scrollBottom()) {
                m_screen->scrollDown(m_cursor.row, m_screen->scrollBottom(), n, blankCell());
                carriageReturn();
            }
            break;
        case 'M':
            if (m_cursor.row >= m_screen->scrollTop() && m_cursor.row <= m_screen->scrollBottom()) {
                m_screen->scrollUp(m_cursor.row, m_screen->scrollBottom(), n, blankCell(), nullptr);
                carriageReturn();
            }
            break;
        default: break;
    }
}

void Terminal::csiScroll(const CsiParams& p, char f) {
    const int n = p.getNonZero(0, 1);
    if (f == 'S') {
        const bool toHistory = !alternateScreenActive() && m_screen->scrollTop() == 0 &&
                               m_scrollback.maxLines() > 0;
        notifyScrolledOut(std::min(n, m_screen->scrollBottom() + 1));
        m_screen->scrollUp(m_screen->scrollTop(), m_screen->scrollBottom(), n, blankCell(),
                           alternateScreenActive() ? nullptr : &m_scrollback);
        if (toHistory) {
            ++m_scrollbackGen;
        }
    } else if (f == 'T') {
        m_screen->scrollDown(m_screen->scrollTop(), m_screen->scrollBottom(), n, blankCell());
    }
}

void Terminal::csi(const CsiParams& p, char f) {
    if (p.prefix == '>' || p.prefix == '=') {
        if (f == 'c') {
            csiDeviceAttributes(p);
        }
        return;
    }
    if (p.prefix == '?') {
        switch (f) {
            case 'h': csiModes(p, true); break;
            case 'l': csiModes(p, false); break;
            case 'n': csiDeviceStatus(p); break;
            case 'p':
                if (p.intermediate == '$') {
                    csiRequestMode(p);
                }
                break;
            case 'J': csiErase(p, 'J'); break;
            case 'K': csiErase(p, 'K'); break;
            default: break;
        }
        return;
    }
    if (p.prefix != 0) {
        return;
    }
    if (p.intermediate == ' ') {
        if (f == 'q') {
            setCursorStyle(p.get(0, 0));
        }
        return;
    }
    if (p.intermediate == '!') {
        if (f == 'p') {
            softReset();
        }
        return;
    }
    if (p.intermediate == '$') {
        if (f == 'p') {
            csiRequestMode(p);
        }
        return;
    }
    if (p.intermediate != 0) {
        return;
    }

    switch (f) {
        case 'A': case 'B': case 'C': case 'D': case 'E': case 'F': case 'G': case 'H':
        case 'I': case 'Z': case 'a': case 'd': case 'e': case 'f': case '`':
            csiCursor(p, f);
            break;
        case 'J': case 'K': case 'X': csiErase(p, f); break;
        case '@': case 'P': case 'L': case 'M': csiEditing(p, f); break;
        case 'S': case 'T': csiScroll(p, f); break;
        case 'm': applySgr(p); break;
        case 'h': csiModes(p, true); break;
        case 'l': csiModes(p, false); break;
        case 'n': csiDeviceStatus(p); break;
        case 'c': csiDeviceAttributes(p); break;
        case 'r': {
            if (p.count == 0 || (!p.has(0) && !p.has(1))) {
                m_screen->resetScrollRegion();
                moveTo(minRow(), 0);
                break;
            }
            const int top = p.getNonZero(0, 1);
            const int bottom = p.getNonZero(1, m_rows);
            if (top < bottom && bottom <= m_rows) {
                setScrollRegion(top - 1, bottom - 1);
            }
            break;
        }
        case 's': saveCursor(); break;
        case 'u': restoreCursor(); break;
        case 'g': {
            const int how = p.get(0, 0);
            if (how == 0) {
                m_tabStops[static_cast<std::size_t>(m_cursor.col)] = 0;
            } else if (how == 3) {
                std::fill(m_tabStops.begin(), m_tabStops.end(), std::uint8_t{0});
            }
            break;
        }
        case 'b':
            if (m_lastPrinted != 0) {
                const int n = p.getNonZero(0, 1);
                const char32_t cp = m_lastPrinted;
                for (int i = 0; i < n; ++i) {
                    putChar(cp);
                }
            }
            break;
        default: break;  // unsupported sequences (window ops, etc.) are ignored
    }
}

}  // namespace st::term
