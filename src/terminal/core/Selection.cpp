#include "terminal/core/Selection.h"

#include <algorithm>

namespace st::term {

namespace {

bool isWordChar(char32_t cp) noexcept {
    if (cp == 0 || cp == U' ') {
        return false;
    }
    if (cp >= 0x80) {
        return true;
    }
    if ((cp >= U'0' && cp <= U'9') || (cp >= U'a' && cp <= U'z') || (cp >= U'A' && cp <= U'Z')) {
        return true;
    }
    return std::u32string_view(U"_-./~:@%+=\\").find(cp) != std::u32string_view::npos;
}

// Position of the base cell for column `col` (steps back over a continuation).
int baseCol(std::span<const Cell> cells, int col) noexcept {
    if (col > 0 && static_cast<std::size_t>(col) < cells.size() &&
        cells[static_cast<std::size_t>(col)].isContinuation()) {
        return col - 1;
    }
    return col;
}

}  // namespace

void Selection::clear() noexcept {
    if (m_active) {
        m_active = false;
        ++m_revision;
    }
}

Selection::Span Selection::expand(LinePoint p, const LineSource& source) const {
    const int cols = source.columns();
    p.col = std::clamp(p.col, 0, std::max(cols - 1, 0));
    std::vector<Cell> scratch;
    bool wrapped = false;

    if (m_mode == SelectionMode::Word) {
        const auto cells = source.line(p.line, scratch, wrapped);
        const int c = baseCol(cells, p.col);
        if (static_cast<std::size_t>(c) >= cells.size()) {
            return {{p.line, c}, {p.line, c}};
        }
        const bool word = isWordChar(cells[static_cast<std::size_t>(c)].cp);
        int lo = c;
        int hi = c;
        while (lo > 0 && isWordChar(cells[static_cast<std::size_t>(baseCol(cells, lo - 1))].cp) == word) {
            lo = baseCol(cells, lo - 1);
        }
        while (static_cast<std::size_t>(hi + 1) < cells.size() &&
               isWordChar(cells[static_cast<std::size_t>(hi + 1)].cp) == word) {
            ++hi;
        }
        if (static_cast<std::size_t>(hi) < cells.size() && cells[static_cast<std::size_t>(hi)].isWide()) {
            ++hi;
        }
        return {{p.line, lo}, {p.line, hi}};
    }

    if (m_mode == SelectionMode::Line) {
        std::int64_t first = p.line;
        std::int64_t last = p.line;
        // Extend over soft-wrapped continuations in both directions.
        while (first > source.firstLine()) {
            bool w = false;
            (void)source.line(first - 1, scratch, w);
            if (!w) {
                break;
            }
            --first;
        }
        for (;;) {
            bool w = false;
            (void)source.line(last, scratch, w);
            if (!w || last + 1 >= source.endLine()) {
                break;
            }
            ++last;
        }
        return {{first, 0}, {last, std::max(cols - 1, 0)}};
    }

    return {p, p};
}

void Selection::begin(LinePoint point, SelectionMode mode, const LineSource& source) {
    m_mode = mode;
    m_active = true;
    m_anchor = expand(point, source);
    m_head = m_anchor;
    recompute();
}

void Selection::extend(LinePoint point, const LineSource& source) {
    if (!m_active) {
        return;
    }
    m_head = expand(point, source);
    recompute();
}

void Selection::selectAll(const LineSource& source) {
    m_mode = SelectionMode::Character;
    m_active = true;
    const std::int64_t last = std::max(source.endLine() - 1, source.firstLine());
    m_anchor = {{source.firstLine(), 0}, {source.firstLine(), 0}};
    const int end = std::max(source.columns() - 1, 0);
    m_head = {{last, end}, {last, end}};
    recompute();
}

void Selection::recompute() {
    const LinePoint lo = std::min(m_anchor.lo, m_head.lo);
    const LinePoint hi = std::max(m_anchor.hi, m_head.hi);
    m_start = lo;
    m_end = hi;
    if (m_mode == SelectionMode::Rectangular) {
        // The rectangle is spanned by the raw corner points.
        const int c0 = std::min(m_anchor.lo.col, m_head.lo.col);
        const int c1 = std::max(m_anchor.lo.col, m_head.lo.col);
        const std::int64_t l0 = std::min(m_anchor.lo.line, m_head.lo.line);
        const std::int64_t l1 = std::max(m_anchor.lo.line, m_head.lo.line);
        m_start = {l0, c0};
        m_end = {l1, c1};
    }
    ++m_revision;
}

std::optional<std::pair<int, int>> Selection::columnsOn(std::int64_t line, int columns) const noexcept {
    if (!m_active || line < m_start.line || line > m_end.line || columns <= 0) {
        return std::nullopt;
    }
    const int last = columns - 1;
    switch (m_mode) {
        case SelectionMode::Rectangular:
            return std::make_pair(std::min(m_start.col, last), std::min(m_end.col, last));
        case SelectionMode::Line:
            return std::make_pair(0, last);
        default: break;
    }
    const int c0 = line == m_start.line ? m_start.col : 0;
    const int c1 = line == m_end.line ? m_end.col : last;
    if (c0 > c1) {
        return std::nullopt;
    }
    return std::make_pair(std::min(c0, last), std::min(c1, last));
}

bool Selection::contains(std::int64_t line, int col, int columns) const noexcept {
    const auto span = columnsOn(line, columns);
    return span && col >= span->first && col <= span->second;
}

std::string Selection::text(const LineSource& source, const SelectionTextOptions& options) const {
    std::string out;
    if (!m_active) {
        return out;
    }
    const int columns = source.columns();
    std::vector<Cell> scratch;
    const std::int64_t first = std::max(m_start.line, source.firstLine());
    const std::int64_t last = std::min(m_end.line, source.endLine() - 1);

    for (std::int64_t line = first; line <= last; ++line) {
        bool wrapped = false;
        const auto cells = source.line(line, scratch, wrapped);
        const auto span = columnsOn(line, columns);
        if (!span) {
            continue;
        }
        int c0 = span->first;
        if (c0 > 0 && static_cast<std::size_t>(c0) < cells.size() &&
            cells[static_cast<std::size_t>(c0)].isContinuation()) {
            --c0;  // never start in the middle of a wide character
        }
        int c1 = std::min<int>(span->second, static_cast<int>(cells.size()) - 1);
        const bool joinsNext = wrapped && m_mode != SelectionMode::Rectangular && line < last;

        // Drop blanks beyond the end of the line's content unless the row
        // continues on the next one; blanks before real text are kept.
        if (options.trimTrailingSpaces && !joinsNext) {
            int lastContent = static_cast<int>(cells.size()) - 1;
            while (lastContent >= 0 && cells[static_cast<std::size_t>(lastContent)].isEmptyText() &&
                   !cells[static_cast<std::size_t>(lastContent)].isContinuation()) {
                --lastContent;
            }
            c1 = std::min(c1, lastContent);
        }
        std::string piece;
        for (int c = c0; c <= c1; ++c) {
            const Cell& cell = cells[static_cast<std::size_t>(c)];
            if (cell.isContinuation() || (cell.attrs & attr::Spacer) != 0) {
                continue;
            }
            appendCellText(piece, cell, source.clusters());
        }
        out += piece;
        if (line < last && !joinsNext) {
            out += options.newline;
        }
    }
    return out;
}

}  // namespace st::term
