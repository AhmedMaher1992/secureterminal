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
// owned, so scrolling is a rotation of Row objects (no cell copying) and
// per-row damage tracking is trivial.
class Screen {
public:
    Screen(int cols, int rows);

    [[nodiscard]] int cols() const noexcept { return m_cols; }
    [[nodiscard]] int rows() const noexcept { return m_rows; }

    [[nodiscard]] Row& row(int r) noexcept { return m_grid[static_cast<std::size_t>(r)]; }
    [[nodiscard]] const Row& row(int r) const noexcept {
        return m_grid[static_cast<std::size_t>(r)];
    }
    [[nodiscard]] Cell& cell(int r, int c) noexcept {
        return m_grid[static_cast<std::size_t>(r)].cells[static_cast<std::size_t>(c)];
    }
    [[nodiscard]] const Cell& cell(int r, int c) const noexcept {
        return m_grid[static_cast<std::size_t>(r)].cells[static_cast<std::size_t>(c)];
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
    void clearRow(Row& row, const Cell& blank);

    int m_cols;
    int m_rows;
    int m_top = 0;
    int m_bottom;
    std::vector<Row> m_grid;
};

}  // namespace st::term
