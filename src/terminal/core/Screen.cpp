#include "terminal/core/Screen.h"

#include <algorithm>

namespace st::term {

Screen::Screen(int cols, int rows) : m_cols(cols), m_rows(rows), m_bottom(rows - 1) {
    m_grid.resize(static_cast<std::size_t>(rows));
    for (Row& row : m_grid) {
        row.cells.assign(static_cast<std::size_t>(cols), Cell{});
    }
}

void Screen::setScrollRegion(int top, int bottom) noexcept {
    m_top = std::clamp(top, 0, m_rows - 1);
    m_bottom = std::clamp(bottom, m_top, m_rows - 1);
}

void Screen::normalize() {
    if (m_base != 0) {
        std::rotate(m_grid.begin(), m_grid.begin() + static_cast<std::ptrdiff_t>(m_base), m_grid.end());
        m_base = 0;
    }
}

void Screen::assign(std::vector<Row>&& rows, int cols) {
    m_grid = std::move(rows);
    m_base = 0;
    m_cols = cols;
    m_rows = static_cast<int>(m_grid.size());
    resetScrollRegion();
    markAllDirty();
}

void Screen::resizeSimple(int cols, int rows) {
    normalize();
    m_grid.resize(static_cast<std::size_t>(rows));
    for (Row& row : m_grid) {
        row.cells.resize(static_cast<std::size_t>(cols), Cell{});
        row.dirty = true;
        // A cut wide character must not leave a dangling half.
        if (!row.cells.empty() && row.cells.back().isWide()) {
            row.cells.back() = Cell{};
        }
        if (!row.cells.empty() && row.cells.front().isContinuation()) {
            row.cells.front() = Cell{};
        }
    }
    m_cols = cols;
    m_rows = rows;
    resetScrollRegion();
}

void Screen::clearRow(Row& row, const Cell& blank) {
    std::fill(row.cells.begin(), row.cells.end(), blank);
    row.wrapped = false;
    row.dirty = true;
}

void Screen::clearAll(const Cell& blank) {
    for (Row& row : m_grid) {
        clearRow(row, blank);
    }
}

void Screen::eraseCells(int r, int from, int to, const Cell& blank) {
    Row& row = this->row(r);
    from = std::clamp(from, 0, m_cols);
    to = std::clamp(to, from, m_cols);
    // Erasing half of a wide character erases the other half too.
    if (from > 0 && from < m_cols && row.cells[static_cast<std::size_t>(from)].isContinuation()) {
        row.cells[static_cast<std::size_t>(from - 1)] = blank;
    }
    if (to > 0 && to < m_cols && row.cells[static_cast<std::size_t>(to)].isContinuation()) {
        row.cells[static_cast<std::size_t>(to)] = blank;
    }
    std::fill(row.cells.begin() + from, row.cells.begin() + to, blank);
    if (to == m_cols) {
        row.wrapped = false;
    }
    row.dirty = true;
}

void Screen::insertCells(int r, int col, int count, const Cell& blank) {
    Row& row = this->row(r);
    col = std::clamp(col, 0, m_cols - 1);
    count = std::clamp(count, 0, m_cols - col);
    if (count == 0) {
        return;
    }
    if (row.cells[static_cast<std::size_t>(col)].isContinuation()) {
        row.cells[static_cast<std::size_t>(col - 1)] = blank;
        row.cells[static_cast<std::size_t>(col)] = blank;
    }
    auto first = row.cells.begin() + col;
    std::rotate(first, row.cells.end() - count, row.cells.end());
    std::fill(first, first + count, blank);
    // A wide character split by the right edge becomes blank.
    if (row.cells.back().isWide()) {
        row.cells.back() = blank;
    }
    row.dirty = true;
}

void Screen::deleteCells(int r, int col, int count, const Cell& blank) {
    Row& row = this->row(r);
    col = std::clamp(col, 0, m_cols - 1);
    count = std::clamp(count, 0, m_cols - col);
    if (count == 0) {
        return;
    }
    if (row.cells[static_cast<std::size_t>(col)].isContinuation()) {
        row.cells[static_cast<std::size_t>(col - 1)] = blank;
    }
    auto first = row.cells.begin() + col;
    std::rotate(first, first + count, row.cells.end());
    std::fill(row.cells.end() - count, row.cells.end(), blank);
    if (col < m_cols && row.cells[static_cast<std::size_t>(col)].isContinuation()) {
        row.cells[static_cast<std::size_t>(col)] = blank;
    }
    row.dirty = true;
}

void Screen::scrollUp(int top, int bottom, int n, const Cell& blank, Scrollback* history) {
    top = std::clamp(top, 0, m_rows - 1);
    bottom = std::clamp(bottom, top, m_rows - 1);
    n = std::clamp(n, 0, bottom - top + 1);
    if (n == 0) {
        return;
    }
    if (history != nullptr && top == 0) {
        for (int i = 0; i < n; ++i) {
            const Row& leaving = row(i);
            history->push(leaving.cells, leaving.wrapped);
        }
    }
    if (top == 0 && bottom == m_rows - 1) {  // whole screen: move the ring base, no row moves
        m_base = index(n);
        for (int r = bottom - n + 1; r <= bottom; ++r) {
            clearRow(row(r), blank);
        }
        markAllDirty();
        return;
    }
    normalize();
    const auto first = m_grid.begin() + top;
    std::rotate(first, first + n, m_grid.begin() + bottom + 1);
    for (int r = bottom - n + 1; r <= bottom; ++r) {
        clearRow(row(r), blank);
    }
    for (int r = top; r <= bottom; ++r) {
        row(r).dirty = true;
    }
}

void Screen::scrollDown(int top, int bottom, int n, const Cell& blank) {
    top = std::clamp(top, 0, m_rows - 1);
    bottom = std::clamp(bottom, top, m_rows - 1);
    n = std::clamp(n, 0, bottom - top + 1);
    if (n == 0) {
        return;
    }
    if (top == 0 && bottom == m_rows - 1) {  // whole screen: move the ring base back
        m_base = index(m_rows - n);
        for (int r = 0; r < n; ++r) {
            clearRow(row(r), blank);
        }
        markAllDirty();
        return;
    }
    normalize();
    const auto first = m_grid.begin() + top;
    std::rotate(first, m_grid.begin() + bottom + 1 - n, m_grid.begin() + bottom + 1);
    for (int r = top; r < top + n; ++r) {
        clearRow(row(r), blank);
    }
    for (int r = top; r <= bottom; ++r) {
        row(r).dirty = true;
    }
}

void Screen::markAllDirty() noexcept {
    for (Row& row : m_grid) {
        row.dirty = true;
    }
}

void Screen::clearDirty() noexcept {
    for (Row& row : m_grid) {
        row.dirty = false;
    }
}

}  // namespace st::term
