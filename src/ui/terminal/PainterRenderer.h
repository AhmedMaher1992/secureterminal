#pragma once

#include <QFont>
#include <QString>
#include <vector>

#include "ui/terminal/TerminalRenderer.h"

namespace st::ui {

// Renderer based on QPainter. Per row it draws merged background runs, then
// text runs (consecutive ASCII cells sharing a style are drawn with a single
// drawText call), then decorations. There is no per-cell QString, QColor or
// widget. Fonts use absolute letter spacing so a run stays aligned with the
// cell grid even when the font advance is not a whole number of pixels.
class PainterRenderer final : public TerminalRenderer {
public:
    PainterRenderer();

    void setFont(const TerminalFontConfig& config, qreal devicePixelRatio) override;
    void setPalette(const TerminalPalette& palette) override { m_palette = palette; }
    [[nodiscard]] const TerminalFontConfig& fontConfig() const noexcept override { return m_config; }
    [[nodiscard]] const CellMetrics& metrics() const noexcept override { return m_metrics; }
    [[nodiscard]] const TerminalPalette& palette() const noexcept override { return m_palette; }
    void paint(QPainter& painter, const QRectF& clip, const FrameParams& frame) override;

    // Number of rows drawn by the last paint() call (for tests and statistics).
    [[nodiscard]] int lastPaintedRows() const noexcept { return m_rowsPainted; }

private:
    struct Colors {
        QRgb fg;
        QRgb bg;
        bool hidden;
    };

    void paintRow(QPainter& p, const FrameParams& frame, int visibleRow);
    void paintCursor(QPainter& p, const FrameParams& frame);
    [[nodiscard]] Colors resolve(const st::term::Cell& cell, bool selected, bool reverseVideo, bool searchMatch = false) const noexcept;
    [[nodiscard]] const QFont& fontFor(bool bold, bool italic) const noexcept {
        return m_fonts[(bold ? 2 : 0) + (italic ? 1 : 0)];
    }
    void drawGlyph(QPainter& p, const st::term::Cell& cell, qreal x, qreal y, QRgb color,
                   const st::term::ClusterTable& clusters);

    TerminalFontConfig m_config;
    CellMetrics m_metrics;
    TerminalPalette m_palette;
    QFont m_fonts[4];
    std::vector<st::term::Cell> m_scratch;
    std::vector<st::term::Cell> m_decorated;  // a decorated copy of the row being painted
    std::vector<CellOverride> m_overrides;
    QString m_run;
    int m_rowsPainted = 0;
};

}  // namespace st::ui
