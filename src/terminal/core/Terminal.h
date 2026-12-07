#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <unordered_map>
#include <string_view>
#include <vector>

#include "terminal/core/Cell.h"
#include "terminal/core/Input.h"
#include "terminal/core/LineSource.h"
#include "terminal/core/Modes.h"
#include "terminal/core/Parser.h"
#include "terminal/core/Screen.h"
#include "terminal/core/Scrollback.h"
#include "terminal/core/Unicode.h"

namespace st::term {

enum class CursorShape : std::uint8_t { Block, Underline, Bar };

struct CursorState {
    int row = 0;
    int col = 0;
    bool visible = true;
    bool blinking = true;
    CursorShape shape = CursorShape::Block;
    bool pendingWrap = false;  // last column was written; next print wraps
};

struct TerminalConfig {
    int cols = 80;
    int rows = 24;
    std::size_t scrollbackLines = 10000;
};

// Everything the terminal reports outward. All callbacks are optional and are
// invoked synchronously from feed()/resize() on the calling thread.
struct TerminalCallbacks {
    std::function<void(std::string_view)> output;  // bytes to send back to the application
    std::function<void(std::string_view)> titleChanged;
    std::function<void()> bell;
    std::function<void(bool alternate)> screenSwitched;
    // A primary-screen row leaving the top of the screen through scrolling (line feed at the bottom, CSI S), whether
    // or not history keeps it. `wrapped` = the logical line continues on the next row. Used for plain-text transcripts.
    std::function<void(std::span<const Cell> cells, bool wrapped)> lineScrolledOut;
};

// The terminal emulator core: parser sink, screen state, modes and scrollback.
// It has no dependency on Qt, transports or the UI, and is single-threaded:
// all calls must come from one thread (see docs/threading.md).
class Terminal final : private ParserSink, public LineSource {
public:
    static constexpr int kMaxColumns = 4096;
    static constexpr int kMaxRows = 1024;

    explicit Terminal(const TerminalConfig& config = {});

    TerminalCallbacks callbacks;

    // --- Input from the application ---
    void feed(const std::uint8_t* data, std::size_t length) { m_parser.feed(data, length); }
    void feed(std::string_view data) { m_parser.feed(data); }

    // --- Geometry ---
    void resize(int cols, int rows);
    [[nodiscard]] int cols() const noexcept { return m_cols; }
    [[nodiscard]] int rows() const noexcept { return m_rows; }

    // --- State ---
    [[nodiscard]] const CursorState& cursor() const noexcept { return m_cursor; }
    [[nodiscard]] bool mode(Mode m) const noexcept { return m_modes.test(m); }
    [[nodiscard]] bool alternateScreenActive() const noexcept { return m_screen == &m_alt; }
    [[nodiscard]] const std::string& title() const noexcept { return m_title; }
    [[nodiscard]] InputModes inputModes() const noexcept;
    [[nodiscard]] const Style& pen() const noexcept { return m_pen; }

    // --- OSC 8 hyperlinks: the target of a cell's link id (empty when none). The UI decides what may be opened.
    [[nodiscard]] std::string_view linkTarget(std::uint16_t id) const noexcept;
    [[nodiscard]] std::size_t linkCount() const noexcept { return m_links.size() - m_freeLinkIds.size(); }
    /// Diagnostics: how often a full link table was scanned for ids nothing refers to any more.
    [[nodiscard]] std::uint64_t linkScans() const noexcept { return m_linkScans; }

    // --- Content access (also via LineSource) ---
    [[nodiscard]] const Screen& screen() const noexcept { return *m_screen; }
    [[nodiscard]] const Scrollback& scrollback() const noexcept { return m_scrollback; }
    [[nodiscard]] std::size_t scrollbackSize() const noexcept {
        return alternateScreenActive() ? 0 : m_scrollback.size();
    }
    // Line id of screen row 0.
    [[nodiscard]] std::int64_t screenTopLine() const noexcept {
        return firstLine() + static_cast<std::int64_t>(scrollbackSize());
    }
    void setScrollbackLimit(std::size_t lines) { m_scrollback.setMaxLines(lines); }
    void clearScrollback();

    std::int64_t firstLine() const noexcept override;
    std::int64_t endLine() const noexcept override;
    int columns() const noexcept override { return m_cols; }
    std::span<const Cell> line(std::int64_t id, std::vector<Cell>& scratch,
                               bool& wrapped) const override;
    const ClusterTable& clusters() const noexcept override { return m_clusters; }

    // --- Damage tracking ---
    [[nodiscard]] bool rowDirty(int row) const noexcept {
        return m_allDirty || m_screen->row(row).dirty;
    }
    [[nodiscard]] bool allDirty() const noexcept { return m_allDirty; }
    [[nodiscard]] bool anyDirty() const noexcept;
    void clearDamage() noexcept;
    // Monotonic counter, incremented whenever lines enter history.
    [[nodiscard]] std::uint64_t scrollbackGeneration() const noexcept { return m_scrollbackGen; }

    // Full reset (RIS). Scrollback is kept.
    void reset();

    // The cursor style a profile configures: what DECSCUSR 0 and a reset return to. Applies to the cursor at once.
    void setDefaultCursorStyle(CursorShape shape, bool blink);
    [[nodiscard]] CursorShape defaultCursorShape() const noexcept { return m_defaultCursorShape; }
    [[nodiscard]] bool defaultCursorBlink() const noexcept { return m_defaultCursorBlink; }

private:
    friend class TerminalTestAccess;

    struct SavedCursor {
        bool valid = false;
        int row = 0;
        int col = 0;
        Style pen;
        bool origin = false;
        bool pendingWrap = false;
        std::uint8_t gl = 0;
        std::uint8_t charset[2] = {0, 0};
    };

    // ParserSink
    void printAscii(const char* text, std::size_t length) override;
    void print(char32_t codePoint) override;
    void execute(std::uint8_t control) override;
    void csi(const CsiParams& params, char finalByte) override;
    void esc(std::string_view intermediates, char finalByte) override;
    void osc(std::string_view data) override;
    void hyperlink(std::string_view paramsAndUri);

    // Printing
    void putChar(char32_t cp);
    void writeCell(int row, int col, char32_t cp, int width);
    void attachCombining(char32_t mark);
    void wrapIfPending();
    void breakWide(Row& row, int col);

    // Cursor and scrolling
    void moveTo(int row, int col) noexcept;
    void lineFeed();
    void reverseIndex();
    void carriageReturn() noexcept;
    void horizontalTab(int count);
    void backTab(int count);
    void setScrollRegion(int top, int bottom);
    void saveCursor();
    void restoreCursor();
    [[nodiscard]] int minRow() const noexcept;
    [[nodiscard]] int maxRow() const noexcept;
    [[nodiscard]] Cell blankCell() const noexcept { return Cell::blank(m_pen.bg); }

    // CSI handlers (TerminalCsi.cpp)
    void csiCursor(const CsiParams& p, char f);
    void csiErase(const CsiParams& p, char f);
    void csiEditing(const CsiParams& p, char f);
    void csiScroll(const CsiParams& p, char f);
    void csiDeviceStatus(const CsiParams& p);
    void csiDeviceAttributes(const CsiParams& p);
    void csiModes(const CsiParams& p, bool enable);
    void csiRequestMode(const CsiParams& p);
    void applySgr(const CsiParams& p);
    void setMode(int number, bool isPrivate, bool enable);
    void onModeChanged(Mode m, bool enable);
    void setCursorStyle(int style);
    void eraseInDisplay(int how);
    void eraseInLine(int how);
    void softReset();

    // Alternate screen
    void switchScreen(bool alternate, bool clearAlt, bool saveRestoreCursor);

    // Resize (TerminalReflow.cpp)
    void reflowPrimary(int newCols, int newRows, int& curRow, int& curCol, bool& pending);
    void resetTabStops();

    void sendOutput(std::string_view bytes) const {
        if (callbacks.output) {
            callbacks.output(bytes);
        }
    }

    int m_cols;
    int m_rows;
    mutable ClusterTable m_clusters;  // interning is logically const
    Scrollback m_scrollback;
    Screen m_primary;
    Screen m_alt;
    Screen* m_screen;
    Parser m_parser;

    CursorState m_cursor;
    Style m_pen;
    std::uint16_t m_link = 0;                 // current OSC 8 hyperlink id for newly written cells
    std::vector<std::string> m_links;         // id - 1 -> target ("" = free)
    std::unordered_map<std::string, std::uint16_t> m_linkIds;
    std::vector<std::uint16_t> m_freeLinkIds;  // reclaimed ids, reused before the table grows
    std::uint64_t m_linkScanMark = 0;          // history lines pushed when the last scan ran
    std::uint64_t m_linkScans = 0;
    bool m_linkScanDone = false;               // the last scan freed nothing
    void reclaimLinkIds();
    ModeSet m_modes;
    std::vector<std::uint8_t> m_tabStops;
    SavedCursor m_savedPrimary;
    SavedCursor m_savedAlt;
    std::uint8_t m_gl = 0;
    std::uint8_t m_charset[2] = {0, 0};  // 0 = ASCII, 1 = DEC special graphics
    char32_t m_lastPrinted = 0;
    std::string m_title;
    bool m_allDirty = true;
    std::uint64_t m_scrollbackGen = 0;
    CursorShape m_defaultCursorShape = CursorShape::Block;
    bool m_defaultCursorBlink = true;

    void notifyScrolledOut(int rows);
};

}  // namespace st::term
