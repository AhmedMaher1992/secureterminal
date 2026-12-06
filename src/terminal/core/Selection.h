#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include "terminal/core/LineSource.h"

namespace st::term {

enum class SelectionMode : std::uint8_t { Character, Word, Line, Rectangular };

struct LinePoint {
    std::int64_t line = 0;  // stable line id (see LineSource)
    int col = 0;

    friend bool operator==(const LinePoint&, const LinePoint&) = default;
    friend bool operator<(const LinePoint& a, const LinePoint& b) noexcept {
        return a.line != b.line ? a.line < b.line : a.col < b.col;
    }
};

struct SelectionTextOptions {
    std::string newline = "\n";
    bool trimTrailingSpaces = true;
};

// A selection in terminal coordinates. It stores stable line ids, so it follows
// its text as output scrolls. It knows nothing about mouse events or widgets.
class Selection {
public:
    [[nodiscard]] bool active() const noexcept { return m_active; }
    [[nodiscard]] SelectionMode mode() const noexcept { return m_mode; }
    // Incremented whenever the selected region changes (for cheap repaint checks).
    [[nodiscard]] std::uint64_t revision() const noexcept { return m_revision; }

    void begin(LinePoint point, SelectionMode mode, const LineSource& source);
    void extend(LinePoint point, const LineSource& source);
    void selectAll(const LineSource& source);
    void clear() noexcept;

    // Normalized inclusive endpoints (start <= end).
    [[nodiscard]] LinePoint start() const noexcept { return m_start; }
    [[nodiscard]] LinePoint end() const noexcept { return m_end; }

    // Inclusive column span selected on `line`, if any.
    [[nodiscard]] std::optional<std::pair<int, int>> columnsOn(std::int64_t line, int columns) const noexcept;
    [[nodiscard]] bool contains(std::int64_t line, int col, int columns) const noexcept;

    [[nodiscard]] std::string text(const LineSource& source,
                                   const SelectionTextOptions& options = {}) const;

private:
    struct Span {
        LinePoint lo;
        LinePoint hi;
    };
    [[nodiscard]] Span expand(LinePoint p, const LineSource& source) const;
    void recompute();

    bool m_active = false;
    SelectionMode m_mode = SelectionMode::Character;
    Span m_anchor;
    Span m_head;
    LinePoint m_start;
    LinePoint m_end;
    std::uint64_t m_revision = 0;
};

}  // namespace st::term
