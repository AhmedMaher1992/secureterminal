#include <algorithm>

#include "terminal/core/Terminal.h"

namespace st::term {

namespace {

Row makeRow(int cols) {
    Row r;
    r.cells.assign(static_cast<std::size_t>(cols), Cell{});
    return r;
}

// Adapts a decoded history line to the current width.
void fitCells(std::vector<Cell>& cells, int cols) {
    cells.resize(static_cast<std::size_t>(cols), Cell{});
    if (!cells.empty() && cells.back().isWide()) {
        cells.back() = Cell{};
    }
    if (!cells.empty() && cells.front().isContinuation()) {
        cells.front() = Cell{};
    }
}

}  // namespace

void Terminal::reflowPrimary(int newCols, int newRows, int& curRow, int& curCol, bool& pending) {
    const int oldCols = m_cols;
    const int oldRows = m_rows;
    Screen& scr = m_primary;
    curRow = std::clamp(curRow, 0, oldRows - 1);
    curCol = std::clamp(curCol, 0, oldCols - 1);

    // Rows below the last content (and below the cursor) are discarded.
    int lastContent = -1;
    for (int r = oldRows - 1; r >= 0 && lastContent < 0; --r) {
        const Row& row = scr.row(r);
        if (row.wrapped || std::any_of(row.cells.begin(), row.cells.end(),
                                       [](const Cell& c) { return !c.isVisuallyBlank(); })) {
            lastContent = r;
        }
    }
    const int keep = std::max(lastContent + 1, curRow + 1);

    // 1. Join soft-wrapped rows into logical lines.
    std::vector<std::vector<Cell>> lines;
    std::vector<Cell> acc;
    std::size_t cursorLine = 0;
    std::size_t cursorOffset = 0;
    for (int r = 0; r < keep; ++r) {
        const Row& row = scr.row(r);
        if (r == curRow) {
            cursorLine = lines.size();
            cursorOffset = acc.size() + static_cast<std::size_t>(curCol) + (pending ? 1U : 0U);
        }
        std::size_t take = row.cells.size();
        if (!row.wrapped) {
            while (take > 0 && row.cells[take - 1].isVisuallyBlank()) {
                --take;
            }
        }
        for (std::size_t c = 0; c < take; ++c) {
            if ((row.cells[c].attrs & attr::Spacer) == 0) {
                acc.push_back(row.cells[c]);
            }
        }
        if (!row.wrapped || r == keep - 1) {
            lines.push_back(std::move(acc));
            acc.clear();
        }
    }

    // 2. Re-wrap at the new width, tracking the cursor.
    std::vector<Row> out;
    int outRow = -1;
    int outCol = 0;
    bool outPending = false;
    for (std::size_t li = 0; li < lines.size(); ++li) {
        std::vector<Cell>& cells = lines[li];
        const bool cursorHere = li == cursorLine;
        if (cursorHere && cursorOffset > cells.size()) {
            cells.resize(cursorOffset, Cell{});
        }
        out.push_back(makeRow(newCols));
        int col = 0;
        bool recorded = false;
        std::size_t i = 0;
        while (i < cells.size()) {
            const Cell& src = cells[i];
            const bool paired = src.isWide() && i + 1 < cells.size() && cells[i + 1].isContinuation();
            int w = paired ? 2 : 1;
            if (w == 2 && newCols < 2) {
                w = 1;
            }
            if (col + w > newCols) {
                if (w == 2 && col == newCols - 1) {
                    Cell filler;
                    filler.attrs = attr::Spacer;
                    out.back().cells[static_cast<std::size_t>(col)] = filler;
                }
                out.back().wrapped = true;
                out.push_back(makeRow(newCols));
                col = 0;
            }
            if (cursorHere && i == cursorOffset) {
                outRow = static_cast<int>(out.size()) - 1;
                outCol = col;
                recorded = true;
            }
            Row& dst = out.back();
            Cell placed = src;
            if (w == 1) {
                // Unpaired, or too narrow to hold a wide character: keep a plain cell.
                placed.attrs = static_cast<std::uint16_t>(placed.attrs & ~(attr::Wide | attr::Continuation));
            }
            dst.cells[static_cast<std::size_t>(col)] = placed;
            if (w == 2) {
                dst.cells[static_cast<std::size_t>(col) + 1] = cells[i + 1];
            }
            col += w;
            i += paired ? 2U : 1U;
        }
        if (cursorHere && !recorded) {
            outRow = static_cast<int>(out.size()) - 1;
            if (col >= newCols) {
                outCol = newCols - 1;
                outPending = true;
            } else {
                outCol = col;
            }
        }
    }

    // 3. Fit vertically: overflow goes to history, extra room pulls history back.
    int total = static_cast<int>(out.size());
    if (total > newRows) {
        const int drop = std::min(total - newRows, outRow);
        for (int i = 0; i < drop; ++i) {
            m_scrollback.push(out[static_cast<std::size_t>(i)].cells,
                              out[static_cast<std::size_t>(i)].wrapped);
        }
        out.erase(out.begin(), out.begin() + drop);
        outRow -= drop;
        out.resize(static_cast<std::size_t>(newRows));
        ++m_scrollbackGen;
    } else if (total < newRows) {
        if (newRows > oldRows) {
            const auto pull = static_cast<int>(
                std::min<std::size_t>(m_scrollback.size(), static_cast<std::size_t>(newRows - total)));
            std::vector<Row> pulled;
            for (int i = 0; i < pull; ++i) {
                Row row;
                bool wrapped = false;
                m_scrollback.popBack(row.cells, wrapped);
                fitCells(row.cells, newCols);
                row.wrapped = wrapped;
                pulled.push_back(std::move(row));
            }
            std::reverse(pulled.begin(), pulled.end());
            out.insert(out.begin(), std::make_move_iterator(pulled.begin()),
                       std::make_move_iterator(pulled.end()));
            outRow += pull;
            if (pull > 0) {
                ++m_scrollbackGen;
            }
        }
        while (static_cast<int>(out.size()) < newRows) {
            out.push_back(makeRow(newCols));
        }
    }

    scr.assign(std::move(out), newCols);
    curRow = outRow;
    curCol = outCol;
    pending = outPending;
}

void Terminal::resize(int cols, int rows) {
    cols = std::clamp(cols, 1, kMaxColumns);
    rows = std::clamp(rows, 1, kMaxRows);
    if (cols == m_cols && rows == m_rows) {
        return;
    }
    const bool altActive = alternateScreenActive();
    m_alt.resizeSimple(cols, rows);

    if (altActive) {
        int r = m_savedPrimary.row;
        int c = m_savedPrimary.col;
        bool pw = m_savedPrimary.pendingWrap;
        reflowPrimary(cols, rows, r, c, pw);
        m_savedPrimary.row = r;
        m_savedPrimary.col = c;
        m_savedPrimary.pendingWrap = pw;
    } else {
        reflowPrimary(cols, rows, m_cursor.row, m_cursor.col, m_cursor.pendingWrap);
    }

    m_cols = cols;
    m_rows = rows;
    m_cursor.row = std::clamp(m_cursor.row, 0, rows - 1);
    m_cursor.col = std::clamp(m_cursor.col, 0, cols - 1);
    for (SavedCursor* s : {&m_savedPrimary, &m_savedAlt}) {
        s->row = std::clamp(s->row, 0, rows - 1);
        s->col = std::clamp(s->col, 0, cols - 1);
    }
    resetTabStops();
    m_allDirty = true;
    m_primary.markAllDirty();
    m_alt.markAllDirty();
}

}  // namespace st::term
