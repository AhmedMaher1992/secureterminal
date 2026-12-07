#pragma once

#include <cstddef>
#include <vector>

#include "terminal/core/Cell.h"
#include "terminal/core/Scrollback.h"

namespace st::term {

struct Row {
    std::vector<Cell> cells;
    bool wrapped = false;  // this row continues on the next row (soft wrap)
    bool dirty = true;     // changed since the last clearDirty()
};

// A fixed-size grid of rows plus its scroll region. Rows are individually
// owned, so scrolling never copies cells and per-row damage tracking is trivial.
// The grid is a ring: scrolling the whole screen (the common case: a line feed
// on the bottom row) only moves the base index, so its cost does not depend on
// the number of rows. Partial scroll regions rotate Row objects.
class Screen {
public:
    Screen(int cols, int rows);

    [[nodiscard]] int cols() const noexcept { return m_cols; }
    [[nodiscard]] int rows() const noexcept { return m_rows; }

    [[nodiscard]] Row& row(int r) noexcept { return m_grid[index(r)]; }
    [[nodiscard]] const Row& row(int r) const noexcept { return m_grid[index(r)]; }
    [[nodiscard]] Cell& cell(int r, int c) noexcept { return m_grid[index(r)].cells[static_cast<std::size_t>(c)]; }
    [[nodiscard]] const Cell& cell(int r, int c) const noexcept {
        return m_grid[index(r)].cells[static_cast<std::size_t>(c)];
    }

    [[nodiscard]] int scrollTop() const noexcept { return m_top; }
    [[nodiscard]] int scrollBottom() const noexcept { return m_bottom; }
    void setScrollRegion(int top, int bottom) noexcept;
    void resetScrollRegion() noexcept { m_top = 0; m_bottom = m_rows - 1; }

    // Replaces all content (used by reflow). Rows must each hold `cols` cells.
    void assign(std::vector<Row>&& rows, int cols);
    // Truncates or pads to the new size without reflow; resets the scroll region.
    void resizeSimple(int cols, int rows);

    void clearAll(const Cell& blank);
    void eraseCells(int r, int from, int to, const Cell& blank);  // [from, to)
    void insertCells(int r, int col, int count, const Cell& blank);
    void deleteCells(int r, int col, int count, const Cell& blank);

    // Scroll the lines [top, bottom] up/down by n. Lines leaving the top of the
    // screen are appended to `history` when it is non-null and top == 0.
    void scrollUp(int top, int bottom, int n, const Cell& blank, Scrollback* history);
    void scrollDown(int top, int bottom, int n, const Cell& blank);

    void markAllDirty() noexcept;
    void clearDirty() noexcept;

private:
    [[nodiscard]] std::size_t index(int r) const noexcept {
        std::size_t i = m_base + static_cast<std::size_t>(r);
        return i >= m_grid.size() ? i - m_grid.size() : i;
    }
    // Rotates the storage so that logical row 0 is m_grid[0] again.
    void normalize();
    void clearRow(Row& row, const Cell& blank);

    int m_cols;
    int m_rows;
    int m_top = 0;
    int m_bottom;
    std::size_t m_base = 0;  // m_grid index of logical row 0
    std::vector<Row> m_grid;
};

}  // namespace st::term
