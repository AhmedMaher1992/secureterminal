#pragma once

#include <QRegularExpression>
#include <QString>
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

#include "sessions/Model.h"
#include "ui/terminal/TerminalRenderer.h"

namespace st::ui {

/// Keyword highlighting and link decoration for the rows being painted (RowDecorator). Rules come from the profile and
/// are data only: they change colour, weight and underline, nothing else. Matching runs on visible rows at paint time;
/// a rule that turns out to be too slow on real output (more than kRuleBudgetMs in one repaint) is switched off for
/// this view and reported once.
class Highlighter final : public RowDecorator {
public:
    static constexpr double kRuleBudgetMs = 8.0;

    void setRules(const std::vector<st::sessions::HighlightRule>& rules);
    [[nodiscard]] int activeRules() const noexcept;
    /// Columns [startCol, endCol] of `lineId` are underlined (the link under the mouse while Ctrl is held).
    void setLinkUnderline(std::optional<std::int64_t> lineId, int startCol, int endCol);
    /// Called when a rule is switched off for being too slow (pattern text for the message).
    void setDisabledCallback(std::function<void(const QString&)> callback) { m_onDisabled = std::move(callback); }

    /// Starts a repaint: per-rule time accounting restarts.
    void beginFrame();
    bool decorate(std::int64_t lineId, std::span<const st::term::Cell> cells, const st::term::ClusterTable& clusters,
                  std::vector<CellOverride>& out) override;

    /// Row text and the column of every UTF-16 unit (shared with link detection).
    static void rowText(std::span<const st::term::Cell> cells, const st::term::ClusterTable& clusters, QString& text,
                        std::vector<int>& columnOf);

private:
    struct Compiled {
        st::sessions::HighlightRule rule;
        QRegularExpression re;
        double spentMs = 0;
        bool disabled = false;
    };
    std::vector<Compiled> m_rules;
    std::optional<std::int64_t> m_linkLine;
    int m_linkStart = 0;
    int m_linkEnd = -1;
    std::function<void(const QString&)> m_onDisabled;
    QString m_text;
    std::vector<int> m_columnOf;
};

}  // namespace st::ui
