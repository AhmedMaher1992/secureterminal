#include "terminal/core/Terminal.h"

#include <algorithm>

namespace st::term {

namespace {

// DEC Special Graphics (line drawing) for 0x5F..0x7E.
constexpr char32_t kDecSpecial[32] = {
    U' ',    0x25C6, 0x2592, 0x2409, 0x240C, 0x240D, 0x240A, 0x00B0,
    0x00B1,  0x2424, 0x240B, 0x2518, 0x2510, 0x250C, 0x2514, 0x253C,
    0x23BA,  0x23BB, 0x2500, 0x23BC, 0x23BD, 0x251C, 0x2524, 0x2534,
    0x252C,  0x2502, 0x2264, 0x2265, 0x03C0, 0x2260, 0x00A3, 0x00B7,
};

char32_t mapCharset(std::uint8_t set, char32_t cp) noexcept {
    if (set == 1 && cp >= 0x5F && cp <= 0x7E) {
        return kDecSpecial[cp - 0x5F];
    }
    return cp;
}

}  // namespace

Terminal::Terminal(const TerminalConfig& config)
    : m_cols(std::clamp(config.cols, 1, kMaxColumns)),
      m_rows(std::clamp(config.rows, 1, kMaxRows)),
      m_scrollback(m_clusters, config.scrollbackLines),
      m_primary(m_cols, m_rows),
      m_alt(m_cols, m_rows),
      m_screen(&m_primary),
      m_parser(*this) {
    reset();
}

InputModes Terminal::inputModes() const noexcept {
    InputModes im;
    im.appCursorKeys = mode(Mode::AppCursorKeys);
    im.appKeypad = mode(Mode::AppKeypad);
    im.newLine = mode(Mode::NewLine);
    im.bracketedPaste = mode(Mode::BracketedPaste);
    im.focusReporting = mode(Mode::FocusReporting);
    im.mouseSgr = mode(Mode::MouseSgr);
    if (mode(Mode::MouseAny)) {
        im.mouse = MouseTracking::Any;
    } else if (mode(Mode::MouseButton)) {
        im.mouse = MouseTracking::Button;
    } else if (mode(Mode::MouseNormal)) {
        im.mouse = MouseTracking::Normal;
    } else if (mode(Mode::MouseX10)) {
        im.mouse = MouseTracking::X10;
    }
    return im;
}

// ---------------------------------------------------------------- content

std::int64_t Terminal::firstLine() const noexcept {
    return alternateScreenActive() ? 0 : static_cast<std::int64_t>(m_scrollback.evicted());
}

std::int64_t Terminal::endLine() const noexcept {
    return firstLine() + static_cast<std::int64_t>(scrollbackSize()) + m_rows;
}

std::span<const Cell> Terminal::line(std::int64_t id, std::vector<Cell>& scratch,
                                     bool& wrapped) const {
    wrapped = false;
    const std::int64_t index = id - firstLine();
    if (index < 0 || id >= endLine()) {
        return {};
    }
    const auto history = static_cast<std::int64_t>(scrollbackSize());
    if (index < history) {
        if (!m_scrollback.read(static_cast<std::size_t>(index), scratch, wrapped)) {
            return {};
        }
        return scratch;
    }
    const Row& row = m_screen->row(static_cast<int>(index - history));
    wrapped = row.wrapped;
    return row.cells;
}

bool Terminal::anyDirty() const noexcept {
    if (m_allDirty) {
        return true;
    }
    for (int r = 0; r < m_rows; ++r) {
        if (m_screen->row(r).dirty) {
            return true;
        }
    }
    return false;
}

void Terminal::clearDamage() noexcept {
    m_allDirty = false;
    m_screen->clearDirty();
}

void Terminal::clearScrollback() {
    m_scrollback.clear();
    ++m_scrollbackGen;
}

// ---------------------------------------------------------------- reset

void Terminal::reset() {
    // The link table survives a reset: history lines keep their link ids, and an id must never come to mean another
    // target while a line still refers to it. Unreferenced ids are reclaimed when the table is full (hyperlink()).
    m_link = 0;
    m_modes.reset();
    m_modes.set(Mode::AutoWrap, true);
    m_modes.set(Mode::CursorVisible, true);
    m_modes.set(Mode::CursorBlink, true);
    m_pen = Style{};
    m_cursor = CursorState{};
    m_cursor.shape = m_defaultCursorShape;
    m_cursor.blinking = m_defaultCursorBlink;
    m_modes.set(Mode::CursorBlink, m_defaultCursorBlink);
    m_savedPrimary = SavedCursor{};
    m_savedAlt = SavedCursor{};
    m_gl = 0;
    m_charset[0] = m_charset[1] = 0;
    m_lastPrinted = 0;
    m_screen = &m_primary;
    m_primary.clearAll(Cell{});
    m_primary.resetScrollRegion();
    m_alt.clearAll(Cell{});
    m_alt.resetScrollRegion();
    resetTabStops();
    m_allDirty = true;
    m_primary.markAllDirty();
}

void Terminal::setDefaultCursorStyle(CursorShape shape, bool blink) {
    m_defaultCursorShape = shape;
    m_defaultCursorBlink = blink;
    m_cursor.shape = shape;
    m_cursor.blinking = blink;
    m_modes.set(Mode::CursorBlink, blink);
}

void Terminal::notifyScrolledOut(int rows) {
    if (!callbacks.lineScrolledOut || alternateScreenActive() || m_screen->scrollTop() != 0) {
        return;
    }
    for (int r = 0; r < rows && r < m_rows; ++r) {
        const Row& row = m_screen->row(r);
        callbacks.lineScrolledOut(std::span<const Cell>(row.cells.data(), row.cells.size()), row.wrapped);
    }
}

void Terminal::resetTabStops() {
    m_tabStops.assign(static_cast<std::size_t>(m_cols), 0);
    for (int c = 0; c < m_cols; c += 8) {
        m_tabStops[static_cast<std::size_t>(c)] = 1;
    }
}

void Terminal::softReset() {
    m_modes.set(Mode::Insert, false);
    m_modes.set(Mode::Origin, false);
    m_modes.set(Mode::AutoWrap, true);
    m_modes.set(Mode::AppCursorKeys, false);
    m_modes.set(Mode::AppKeypad, false);
    m_modes.set(Mode::CursorVisible, true);
    m_cursor.visible = true;
    m_pen = Style{};
    m_gl = 0;
    m_charset[0] = m_charset[1] = 0;
    m_screen->resetScrollRegion();
    m_savedPrimary = SavedCursor{};
    m_savedAlt = SavedCursor{};
}

// ---------------------------------------------------------------- cursor

int Terminal::minRow() const noexcept {
    return mode(Mode::Origin) ? m_screen->scrollTop() : 0;
}

int Terminal::maxRow() const noexcept {
    return mode(Mode::Origin) ? m_screen->scrollBottom() : m_rows - 1;
}

void Terminal::moveTo(int row, int col) noexcept {
    m_cursor.row = std::clamp(row, 0, m_rows - 1);
    m_cursor.col = std::clamp(col, 0, m_cols - 1);
    m_cursor.pendingWrap = false;
}

void Terminal::carriageReturn() noexcept {
    m_cursor.col = 0;
    m_cursor.pendingWrap = false;
}

void Terminal::lineFeed() {
    m_cursor.pendingWrap = false;
    if (m_cursor.row == m_screen->scrollBottom()) {
        const bool toHistory = !alternateScreenActive() && m_screen->scrollTop() == 0 &&
                               m_scrollback.maxLines() > 0;
        notifyScrolledOut(1);
        m_screen->scrollUp(m_screen->scrollTop(), m_screen->scrollBottom(), 1, blankCell(),
                           alternateScreenActive() ? nullptr : &m_scrollback);
        if (toHistory) {
            ++m_scrollbackGen;
        }
    } else if (m_cursor.row < m_rows - 1) {
        ++m_cursor.row;
    }
}

void Terminal::reverseIndex() {
    m_cursor.pendingWrap = false;
    if (m_cursor.row == m_screen->scrollTop()) {
        m_screen->scrollDown(m_screen->scrollTop(), m_screen->scrollBottom(), 1, blankCell());
    } else if (m_cursor.row > 0) {
        --m_cursor.row;
    }
}

void Terminal::horizontalTab(int count) {
    int c = m_cursor.col;
    for (int i = 0; i < count && c < m_cols - 1; ++i) {
        do {
            ++c;
        } while (c < m_cols - 1 && m_tabStops[static_cast<std::size_t>(c)] == 0);
    }
    m_cursor.col = c;
    m_cursor.pendingWrap = false;
}

void Terminal::backTab(int count) {
    int c = m_cursor.col;
    for (int i = 0; i < count && c > 0; ++i) {
        do {
            --c;
        } while (c > 0 && m_tabStops[static_cast<std::size_t>(c)] == 0);
    }
    m_cursor.col = c;
    m_cursor.pendingWrap = false;
}

void Terminal::setScrollRegion(int top, int bottom) {
    m_screen->setScrollRegion(top, bottom);
    moveTo(minRow(), 0);
}

void Terminal::saveCursor() {
    SavedCursor& s = alternateScreenActive() ? m_savedAlt : m_savedPrimary;
    s.valid = true;
    s.row = m_cursor.row;
    s.col = m_cursor.col;
    s.pen = m_pen;
    s.origin = mode(Mode::Origin);
    s.pendingWrap = m_cursor.pendingWrap;
    s.gl = m_gl;
    s.charset[0] = m_charset[0];
    s.charset[1] = m_charset[1];
}

void Terminal::restoreCursor() {
    const SavedCursor& s = alternateScreenActive() ? m_savedAlt : m_savedPrimary;
    if (!s.valid) {
        m_pen = Style{};
        m_modes.set(Mode::Origin, false);
        m_gl = 0;
        m_charset[0] = m_charset[1] = 0;
        moveTo(0, 0);
        return;
    }
    m_pen = s.pen;
    m_modes.set(Mode::Origin, s.origin);
    m_gl = s.gl;
    m_charset[0] = s.charset[0];
    m_charset[1] = s.charset[1];
    moveTo(s.row, s.col);
    m_cursor.pendingWrap = s.pendingWrap;
}

void Terminal::switchScreen(bool alternate, bool clearAlt, bool saveRestoreCursor) {
    if (alternate == alternateScreenActive()) {
        return;
    }
    if (alternate) {
        if (saveRestoreCursor) {
            saveCursor();
        }
        m_screen = &m_alt;
        if (clearAlt) {
            m_alt.clearAll(Cell{});
            m_alt.resetScrollRegion();
        }
        m_modes.set(Mode::AltScreen, true);
    } else {
        m_screen = &m_primary;
        m_modes.set(Mode::AltScreen, false);
        if (saveRestoreCursor) {
            restoreCursor();
        }
    }
    m_cursor.row = std::clamp(m_cursor.row, 0, m_rows - 1);
    m_cursor.col = std::clamp(m_cursor.col, 0, m_cols - 1);
    m_allDirty = true;
    m_screen->markAllDirty();
    if (callbacks.screenSwitched) {
        callbacks.screenSwitched(alternate);
    }
}

// ---------------------------------------------------------------- printing

void Terminal::breakWide(Row& row, int col) {
    if (col < 0 || col >= m_cols) {
        return;
    }
    Cell& c = row.cells[static_cast<std::size_t>(col)];
    if (c.isContinuation()) {
        if (col > 0) {
            row.cells[static_cast<std::size_t>(col - 1)] = blankCell();
        }
        c = blankCell();
    } else if (c.isWide()) {
        c = blankCell();
        if (col + 1 < m_cols) {
            row.cells[static_cast<std::size_t>(col + 1)] = blankCell();
        }
    }
}

void Terminal::writeCell(int row, int col, char32_t cp, int width) {
    Row& r = m_screen->row(row);
    breakWide(r, col);
    const auto penAttrs = static_cast<std::uint16_t>(m_pen.attrs & ~attr::kStructural);
    Cell& c = r.cells[static_cast<std::size_t>(col)];
    c.cp = cp;
    c.fg = m_pen.fg;
    c.bg = m_pen.bg;
    c.link = m_link;
    if (width == 2) {
        breakWide(r, col + 1);
        c.attrs = static_cast<std::uint16_t>(penAttrs | attr::Wide);
        Cell& d = r.cells[static_cast<std::size_t>(col + 1)];
        d.cp = 0;
        d.fg = m_pen.fg;
        d.bg = m_pen.bg;
        d.attrs = static_cast<std::uint16_t>(penAttrs | attr::Continuation);
        d.link = m_link;
    } else {
        c.attrs = penAttrs;
    }
    r.dirty = true;
}

void Terminal::wrapIfPending() {
    if (!m_cursor.pendingWrap) {
        return;
    }
    m_cursor.pendingWrap = false;
    if (!mode(Mode::AutoWrap)) {
        return;
    }
    m_screen->row(m_cursor.row).wrapped = true;
    m_cursor.col = 0;
    lineFeed();
}

void Terminal::attachCombining(char32_t mark) {
    if (mark < 0xA0) {
        return;  // C1 control code points carry no text
    }
    int col = m_cursor.pendingWrap ? m_cursor.col : m_cursor.col - 1;
    if (col < 0) {
        return;
    }
    Row& row = m_screen->row(m_cursor.row);
    if (row.cells[static_cast<std::size_t>(col)].isContinuation() && col > 0) {
        --col;
    }
    Cell& target = row.cells[static_cast<std::size_t>(col)];
    target.cp = m_clusters.combine(target.cp, mark);
    row.dirty = true;
}

void Terminal::putChar(char32_t cp) {
    int width = charWidth(cp);
    if (width == 0) {
        attachCombining(cp);
        return;
    }
    if (width == 2 && m_cols < 2) {
        width = 1;
    }
    wrapIfPending();
    if (width == 2 && m_cursor.col == m_cols - 1) {
        if (!mode(Mode::AutoWrap)) {
            return;
        }
        Row& row = m_screen->row(m_cursor.row);
        Cell filler = blankCell();
        filler.attrs = attr::Spacer;
        row.cells[static_cast<std::size_t>(m_cursor.col)] = filler;
        row.dirty = true;
        row.wrapped = true;
        m_cursor.col = 0;
        lineFeed();
    }
    if (mode(Mode::Insert)) {
        m_screen->insertCells(m_cursor.row, m_cursor.col, width, blankCell());
    }
    writeCell(m_cursor.row, m_cursor.col, cp, width);
    m_cursor.col += width;
    if (m_cursor.col >= m_cols) {
        m_cursor.col = m_cols - 1;
        m_cursor.pendingWrap = mode(Mode::AutoWrap);
    }
    m_lastPrinted = cp;
}

void Terminal::print(char32_t codePoint) { putChar(mapCharset(0, codePoint)); }

void Terminal::printAscii(const char* text, std::size_t length) {
    if (length == 0) {
        return;
    }
    const std::uint8_t set = m_charset[m_gl];
    if (set != 0 || mode(Mode::Insert)) {
        for (std::size_t i = 0; i < length; ++i) {
            putChar(mapCharset(set, static_cast<unsigned char>(text[i])));
        }
        return;
    }

    const auto penAttrs = static_cast<std::uint16_t>(m_pen.attrs & ~attr::kStructural);
    const bool autoWrap = mode(Mode::AutoWrap);
    std::size_t i = 0;
    while (i < length) {
        wrapIfPending();
        Row& row = m_screen->row(m_cursor.row);
        const int col = m_cursor.col;
        const std::size_t room = static_cast<std::size_t>(m_cols - col);
        const std::size_t n = std::min(room, length - i);
        for (std::size_t k = 0; k < n; ++k) {
            Cell& c = row.cells[static_cast<std::size_t>(col) + k];
            if ((c.attrs & (attr::Wide | attr::Continuation)) != 0) {
                breakWide(row, col + static_cast<int>(k));
            }
            c.cp = static_cast<unsigned char>(text[i + k]);
            c.fg = m_pen.fg;
            c.bg = m_pen.bg;
            c.attrs = penAttrs;
            c.link = m_link;
        }
        row.dirty = true;
        i += n;
        const int next = col + static_cast<int>(n);
        if (next >= m_cols) {
            m_cursor.col = m_cols - 1;
            m_cursor.pendingWrap = autoWrap;
        } else {
            m_cursor.col = next;
        }
    }
    m_lastPrinted = static_cast<unsigned char>(text[length - 1]);
}

// ---------------------------------------------------------------- controls

void Terminal::execute(std::uint8_t control) {
    switch (control) {
        case 0x07:
            if (callbacks.bell) {
                callbacks.bell();
            }
            break;
        case 0x08:
            if (m_cursor.col > 0) {
                --m_cursor.col;
            }
            m_cursor.pendingWrap = false;
            break;
        case 0x09: horizontalTab(1); break;
        case 0x0A:
        case 0x0B:
        case 0x0C:
            lineFeed();
            if (mode(Mode::NewLine)) {
                carriageReturn();
            }
            break;
        case 0x0D: carriageReturn(); break;
        case 0x0E: m_gl = 1; break;
        case 0x0F: m_gl = 0; break;
        default: break;
    }
}

void Terminal::esc(std::string_view intermediates, char finalByte) {
    if (intermediates.empty()) {
        switch (finalByte) {
            case '7': saveCursor(); break;
            case '8': restoreCursor(); break;
            case 'D': lineFeed(); break;
            case 'E':
                lineFeed();
                carriageReturn();
                break;
            case 'M': reverseIndex(); break;
            case 'H':
                m_tabStops[static_cast<std::size_t>(m_cursor.col)] = 1;
                break;
            case 'c': reset(); break;
            case '=': m_modes.set(Mode::AppKeypad, true); break;
            case '>': m_modes.set(Mode::AppKeypad, false); break;
            default: break;
        }
        return;
    }
    if (intermediates == "(" || intermediates == ")") {
        const std::size_t slot = intermediates == "(" ? 0 : 1;
        m_charset[slot] = finalByte == '0' ? 1 : 0;
        return;
    }
    if (intermediates == "#" && finalByte == '8') {
        for (int r = 0; r < m_rows; ++r) {
            Row& row = m_screen->row(r);
            std::fill(row.cells.begin(), row.cells.end(), Cell{U'E'});
            row.wrapped = false;
            row.dirty = true;
        }
        moveTo(0, 0);
    }
}

// OSC 8 ; params ; URI  starts a hyperlink for the following text, an empty URI ends it. The target is only recorded
// here (bounded table, printable ASCII, 2048 bytes at most); whether and how it can be opened is decided by the UI.
// Cells on both screens and lines in history refer to targets by id. When the table is full, ids that nothing refers
// to any more are reclaimed; a scan that frees nothing is not repeated before 1000 more lines entered history.
void Terminal::hyperlink(std::string_view rest) {
    const std::size_t semi = rest.find(';');
    if (semi == std::string_view::npos) {
        return;
    }
    const std::string_view uri = rest.substr(semi + 1);
    if (uri.empty()) {
        m_link = 0;
        return;
    }
    constexpr std::size_t kMaxUri = 2048;
    constexpr std::size_t kMaxLinks = 4096;
    const bool printable = std::all_of(uri.begin(), uri.end(), [](char ch) {
        const auto c = static_cast<unsigned char>(ch);
        return c > 0x20 && c < 0x7f;
    });
    if (uri.size() > kMaxUri || !printable) {
        m_link = 0;
        return;
    }
    const auto known = m_linkIds.find(std::string(uri));
    if (known != m_linkIds.end()) {
        m_link = known->second;
        return;
    }
    if (m_freeLinkIds.empty() && m_links.size() >= kMaxLinks) {
        reclaimLinkIds();
    }
    if (!m_freeLinkIds.empty()) {
        m_link = m_freeLinkIds.back();
        m_freeLinkIds.pop_back();
        m_links[m_link - 1] = std::string(uri);
    } else if (m_links.size() < kMaxLinks) {
        m_links.emplace_back(uri);
        m_link = static_cast<std::uint16_t>(m_links.size());
    } else {
        m_link = 0;  // every id is still referenced: further links show as plain text for now
        return;
    }
    m_linkIds.emplace(std::string(uri), m_link);
}

void Terminal::reclaimLinkIds() {
    const std::uint64_t pushed = m_scrollback.evicted() + m_scrollback.size();
    if (m_linkScanDone && pushed < m_linkScanMark + 1000) {
        return;  // the last scan found nothing free and history has barely moved since
    }
    std::vector<bool> used(m_links.size() + 1, false);
    m_scrollback.collectLinkIds(used);
    for (const Screen* screen : {&m_primary, &m_alt}) {
        for (int r = 0; r < screen->rows(); ++r) {
            for (const Cell& c : screen->row(r).cells) {
                used[c.link < used.size() ? c.link : 0] = true;
            }
        }
    }
    for (std::size_t id = 1; id <= m_links.size(); ++id) {
        if (used[id] || m_links[id - 1].empty()) {
            continue;
        }
        m_linkIds.erase(m_links[id - 1]);
        m_links[id - 1].clear();
        m_freeLinkIds.push_back(static_cast<std::uint16_t>(id));
    }
    ++m_linkScans;
    m_linkScanDone = m_freeLinkIds.empty();
    m_linkScanMark = pushed;
}

std::string_view Terminal::linkTarget(std::uint16_t id) const noexcept {
    if (id == 0 || id > m_links.size()) {
        return {};
    }
    return m_links[id - 1];
}

void Terminal::osc(std::string_view data) {
    const std::size_t semi = data.find(';');
    if (semi == std::string_view::npos) {
        return;
    }
    const std::string_view command = data.substr(0, semi);
    if (command == "8") {
        hyperlink(data.substr(semi + 1));
        return;
    }
    if (command != "0" && command != "2") {
        return;  // other OSC commands (clipboard, ...) are deliberately ignored
    }
    std::string_view text = data.substr(semi + 1);
    constexpr std::size_t kMaxTitle = 1024;
    if (text.size() > kMaxTitle) {
        std::size_t cut = kMaxTitle;
        while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) {
            --cut;
        }
        text = text.substr(0, cut);
    }
    std::string clean;
    clean.reserve(text.size());
    for (const char ch : text) {
        const auto u = static_cast<unsigned char>(ch);
        if (u >= 0x20 && u != 0x7F) {
            clean.push_back(ch);
        }
    }
    m_title = clean;
    if (callbacks.titleChanged) {
        callbacks.titleChanged(m_title);
    }
}

}  // namespace st::term
