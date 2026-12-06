#include "ui/terminal/TerminalSearchProvider.h"

#include <algorithm>

namespace st::ui {
namespace {

struct RowText {
    QString text;
    std::vector<st::term::LinePoint> points;
    bool wrapped = false;
};

bool isWordChar(const QString& text, qsizetype i) {
    if (i < 0 || i >= text.size()) return false;
    const QChar c = text.at(i);
    const auto category = c.category();
    return c.isLetterOrNumber() || category == QChar::Mark_NonSpacing || category == QChar::Mark_SpacingCombining ||
           category == QChar::Mark_Enclosing || c == QLatin1Char('_');
}

RowText makeRow(const st::term::LineSource& source, std::int64_t lineId, bool caseSensitive) {
    RowText row;
    std::vector<st::term::Cell> scratch;
    const auto cells = source.line(lineId, scratch, row.wrapped);
    qsizetype last = static_cast<qsizetype>(cells.size());
    if (!row.wrapped) {
        while (last > 0 && cells[static_cast<std::size_t>(last - 1)].isEmptyText()) --last;
    }
    for (qsizetype col = 0; col < last; ++col) {
        const auto& cell = cells[static_cast<std::size_t>(col)];
        if (cell.isContinuation() || (cell.attrs & st::term::attr::Spacer) != 0) continue;
        std::string utf8;
        st::term::appendCellText(utf8, cell, source.clusters());
        QString piece = QString::fromUtf8(utf8.data(), static_cast<qsizetype>(utf8.size()));
        if (!caseSensitive) piece = piece.toCaseFolded();
        for (QChar c : piece) {
            row.text += c;
            row.points.push_back({lineId, static_cast<int>(col)});
        }
    }
    return row;
}

}  // namespace

void TerminalSearchProvider::begin(const st::term::LineSource& source, QString query, TerminalSearchOptions options,
                                   st::term::LinePoint from, Direction direction, bool wrap) {
    cancel();
    m_source = &source;
    m_query = std::move(query);
    m_options = options;
    m_compareQuery = options.caseSensitive ? m_query : m_query.toCaseFolded();
    m_from = from;
    m_direction = direction;
    m_wrap = wrap;
    m_first = options.firstLine >= 0 ? std::max(source.firstLine(), options.firstLine) : source.firstLine();
    m_end = options.endLine >= 0 ? std::min(source.endLine(), options.endLine) : source.endLine();
    if (m_compareQuery.size() > 1024) {
        m_query = m_query.left(1024);
        m_compareQuery = options.caseSensitive ? m_query : m_query.toCaseFolded();
    }
    if (m_compareQuery.isEmpty() || m_first >= m_end) {
        m_exhausted = true;
        return;
    }
    m_from.line = std::clamp(m_from.line, m_first, m_end - 1);
    m_from.col = std::clamp(m_from.col, -1, source.columns());
    m_line = m_from.line;
    m_active = true;
}

void TerminalSearchProvider::cancel() noexcept {
    m_source = nullptr;
    m_query.clear();
    m_compareQuery.clear();
    m_carry.clear();
    m_carryPoints.clear();
    m_active = m_found = m_exhausted = m_secondPass = m_carryWrapped = false;
    m_scanned = 0;
}

void TerminalSearchProvider::startSecondPass() {
    if (!m_wrap || m_secondPass) {
        m_active = false;
        m_exhausted = true;
        return;
    }
    m_secondPass = true;
    m_carry.clear();
    m_carryPoints.clear();
    m_carryWrapped = false;
    m_line = m_direction == Direction::Forward ? m_first : m_end - 1;
}

bool TerminalSearchProvider::scanOne(std::int64_t lineId, bool secondPass) {
    const RowText row = makeRow(*m_source, lineId, m_options.caseSensitive);
    QString combined;
    std::vector<st::term::LinePoint> points;
    if (m_direction == Direction::Forward) {
        if (m_carryWrapped) {
            combined = m_carry;
            points = m_carryPoints;
        }
        const qsizetype carryLength = combined.size();
        combined += row.text;
        points.insert(points.end(), row.points.begin(), row.points.end());
        qsizetype pos = 0;
        while ((pos = combined.indexOf(m_compareQuery, pos, Qt::CaseSensitive)) >= 0) {
            const qsizetype matchEnd = pos + m_compareQuery.size();
            const auto start = points[static_cast<std::size_t>(pos)];
            if (matchEnd > carryLength && (secondPass ? start < m_from : m_from < start) &&
                (!m_options.wholeWord || (!isWordChar(combined, pos - 1) && !isWordChar(combined, matchEnd)))) {
                m_match = {start, points[static_cast<std::size_t>(matchEnd - 1)]};
                m_found = true;
                m_active = false;
                return true;
            }
            ++pos;
        }
        m_carryWrapped = row.wrapped;
        m_carry = row.wrapped ? combined.right(std::max<qsizetype>(0, m_compareQuery.size() - 1)) : QString{};
        if (row.wrapped) {
            const std::size_t keep = static_cast<std::size_t>(m_carry.size());
            if (points.size() > keep) points.erase(points.begin(), points.end() - static_cast<std::ptrdiff_t>(keep));
            m_carryPoints = std::move(points);
        } else {
            m_carryPoints.clear();
        }
    } else {
        // Prepend each earlier row to the following wrapped text, then search right-to-left.
        combined = row.text;
        points = row.points;
        if (row.wrapped && !m_carry.isEmpty()) {
            combined += m_carry;
            points.insert(points.end(), m_carryPoints.begin(), m_carryPoints.end());
        }
        const qsizetype rowLength = row.text.size();
        qsizetype pos = combined.size();
        while ((pos = combined.lastIndexOf(m_compareQuery, pos - 1, Qt::CaseSensitive)) >= 0) {
            const qsizetype matchEnd = pos + m_compareQuery.size();
            const auto start = points[static_cast<std::size_t>(pos)];
            if (pos < rowLength && (matchEnd <= rowLength || row.wrapped) &&
                (secondPass ? m_from < start : start < m_from) &&
                (!m_options.wholeWord || (!isWordChar(combined, pos - 1) && !isWordChar(combined, matchEnd)))) {
                m_match = {start, points[static_cast<std::size_t>(matchEnd - 1)]};
                m_found = true;
                m_active = false;
                return true;
            }
            if (pos == 0) break;
        }
        m_carryWrapped = row.wrapped;
        const qsizetype keep = std::max<qsizetype>(0, m_compareQuery.size() - 1);
        m_carry = row.wrapped ? combined.left(std::min(combined.size(), keep)) : QString{};
        if (row.wrapped) {
            m_carryPoints.assign(points.begin(), points.begin() + m_carry.size());
        } else {
            m_carryPoints.clear();
        }
    }
    return false;
}

bool TerminalSearchProvider::advance(std::size_t lineBudget) {
    if (!m_active || m_source == nullptr) return true;
    // A cleared/evicted history range can change while an incremental scan is in progress.
    if (m_source->firstLine() > m_first || m_source->endLine() < m_end) {
        m_first = std::max(m_first, m_source->firstLine());
        m_end = std::min(m_end, m_source->endLine());
        if (m_first >= m_end) {
            m_active = false;
            m_exhausted = true;
            return true;
        }
        m_from.line = std::clamp(m_from.line, m_first, m_end - 1);
        m_line = m_from.line;
        m_carry.clear();
        m_carryPoints.clear();
        m_carryWrapped = false;
    }
    for (std::size_t i = 0; i < lineBudget && m_active; ++i) {
        if (m_line < m_first || m_line >= m_end) {
            startSecondPass();
            if (!m_active) break;
        }
        (void)scanOne(m_line, m_secondPass);
        ++m_scanned;
        if (!m_active) break;
        m_line += m_direction == Direction::Forward ? 1 : -1;
        if (m_secondPass && ((m_direction == Direction::Forward && m_line >= m_from.line) ||
                             (m_direction == Direction::Backward && m_line <= m_from.line))) {
            m_active = false;
            m_exhausted = true;
        }
    }
    return !m_active;
}

}  // namespace st::ui
