#include "ui/terminal/Highlighter.h"

#include <QElapsedTimer>

#include "terminal/core/Unicode.h"

namespace st::ui {

void Highlighter::setRules(const std::vector<st::sessions::HighlightRule>& rules) {
    m_rules.clear();
    for (const auto& r : rules) {
        if (!r.enabled || r.pattern.empty()) continue;
        const QString text = QString::fromStdString(r.pattern);
        Compiled c;
        c.rule = r;
        c.re = QRegularExpression(r.regex ? text : QRegularExpression::escape(text),
                                  r.caseSensitive ? QRegularExpression::NoPatternOption : QRegularExpression::CaseInsensitiveOption);
        if (!c.re.isValid()) continue;  // validated when saved; a stale invalid rule is simply not applied
        c.re.optimize();
        m_rules.push_back(std::move(c));
    }
}

int Highlighter::activeRules() const noexcept {
    int n = 0;
    for (const auto& r : m_rules) n += r.disabled ? 0 : 1;
    return n;
}

void Highlighter::setLinkUnderline(std::optional<std::int64_t> lineId, int startCol, int endCol) {
    m_linkLine = lineId;
    m_linkStart = startCol;
    m_linkEnd = endCol;
}

void Highlighter::beginFrame() {
    for (auto& r : m_rules) r.spentMs = 0;
}

void Highlighter::rowText(std::span<const st::term::Cell> cells, const st::term::ClusterTable& clusters, QString& text,
                          std::vector<int>& columnOf) {
    text.clear();
    columnOf.clear();
    std::string utf8;
    for (std::size_t c = 0; c < cells.size(); ++c) {
        const st::term::Cell& cell = cells[c];
        if (cell.isContinuation()) continue;
        if (cell.cp < 0x80) {
            text.append(QChar(static_cast<char16_t>(cell.cp == 0 ? u' ' : cell.cp)));
            columnOf.push_back(static_cast<int>(c));
            continue;
        }
        utf8.clear();
        st::term::appendCellText(utf8, cell, clusters);
        const QString part = QString::fromUtf8(utf8.data(), static_cast<qsizetype>(utf8.size()));
        text.append(part);
        for (qsizetype i = 0; i < part.size(); ++i) columnOf.push_back(static_cast<int>(c));
    }
}

bool Highlighter::decorate(std::int64_t lineId, std::span<const st::term::Cell> cells, const st::term::ClusterTable& clusters,
                           std::vector<CellOverride>& out) {
    bool any = false;
    if (activeRules() > 0) {
        rowText(cells, clusters, m_text, m_columnOf);
        // Only rows with something on them are matched.
        if (!m_text.trimmed().isEmpty()) {
            QElapsedTimer t;
            for (auto& r : m_rules) {
                if (r.disabled) continue;
                t.start();
                auto it = r.re.globalMatch(m_text);
                while (it.hasNext()) {
                    const auto m = it.next();
                    if (m.capturedLength() == 0) break;
                    const int from = m_columnOf[static_cast<std::size_t>(m.capturedStart())];
                    const int to = m_columnOf[static_cast<std::size_t>(m.capturedEnd() - 1)];
                    for (int c = from; c <= to && c < static_cast<int>(out.size()); ++c) {
                        CellOverride& o = out[static_cast<std::size_t>(c)];
                        o.active = true;
                        o.setForeground = true;
                        o.fg = st::term::rgbColor(static_cast<std::uint8_t>(r.rule.color >> 16), static_cast<std::uint8_t>(r.rule.color >> 8),
                                                  static_cast<std::uint8_t>(r.rule.color));
                        o.bold = o.bold || r.rule.bold;
                        o.underline = o.underline || r.rule.underline;
                    }
                    any = true;
                }
                r.spentMs += static_cast<double>(t.nsecsElapsed()) / 1e6;
                if (r.spentMs > kRuleBudgetMs) {
                    r.disabled = true;  // too slow on this output: stop applying it here
                    if (m_onDisabled) m_onDisabled(QString::fromStdString(r.rule.pattern));
                }
            }
        }
    }
    if (m_linkLine && *m_linkLine == lineId) {
        for (int c = std::max(0, m_linkStart); c <= m_linkEnd && c < static_cast<int>(out.size()); ++c) {
            out[static_cast<std::size_t>(c)].active = true;
            out[static_cast<std::size_t>(c)].underline = true;
            any = true;
        }
    }
    return any;
}

}  // namespace st::ui
