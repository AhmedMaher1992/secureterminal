#include "ui/terminal/PainterRenderer.h"

#include <QFontMetricsF>
#include <algorithm>
#include <cmath>

namespace st::ui {

using st::term::Cell;
using st::term::Mode;
namespace attr = st::term::attr;

namespace {
const Cell kBlankCell{};
}

PainterRenderer::PainterRenderer() : m_palette(TerminalPalette::dark()) {
    setFont(TerminalFontConfig{}, 1.0);
}

void PainterRenderer::setFont(const TerminalFontConfig& config, qreal devicePixelRatio) {
    m_config = config;
    m_metrics = measureCell(config, devicePixelRatio);
    for (int i = 0; i < 4; ++i) {
        m_fonts[i] = makeTerminalFont(config, (i & 2) != 0, (i & 1) != 0);
    }
    const qreal advance = QFontMetricsF(m_fonts[0]).horizontalAdvance(QLatin1Char('M'));
    for (QFont& font : m_fonts) {
        font.setLetterSpacing(QFont::AbsoluteSpacing, m_metrics.cellWidth - advance);
    }
}

PainterRenderer::Colors PainterRenderer::resolve(const Cell& cell, bool selected,
                                                 bool reverseVideo, bool searchMatch) const noexcept {
    QRgb fg = m_palette.resolve(cell.fg, true);
    QRgb bg = m_palette.resolve(cell.bg, false);
    if (((cell.attrs & attr::Inverse) != 0) != reverseVideo) {
        std::swap(fg, bg);
    }
    if ((cell.attrs & attr::Dim) != 0) {
        fg = blend(fg, bg, 45);
    }
    if (searchMatch) {
        bg = m_palette.searchBackground;
    }
    if (selected) {
        bg = m_palette.selectionBackground;
    }
    return {fg, bg, (cell.attrs & attr::Hidden) != 0};
}

void PainterRenderer::drawGlyph(QPainter& p, const Cell& cell, qreal x, qreal y, QRgb color,
                                const st::term::ClusterTable& clusters) {
    QString text;
    if (cell.hasCluster()) {
        for (const char32_t cp : clusters.view(cell.cp)) {
            text += QString::fromUcs4(&cp, 1);
        }
    } else {
        const char32_t cp = cell.cp;
        text = QString::fromUcs4(&cp, 1);
    }
    p.setFont(fontFor((cell.attrs & attr::Bold) != 0, (cell.attrs & attr::Italic) != 0));
    p.setPen(QColor::fromRgba(color));
    // Ink stays inside the glyph's own cells (Phase 12): see the text runs in paintRow.
    p.setClipRect(QRectF(x, y, (cell.isWide() ? 2 : 1) * m_metrics.cellWidth, m_metrics.cellHeight), Qt::ReplaceClip);
    p.drawText(QPointF(x, y + m_metrics.baseline), text);
}

void PainterRenderer::paint(QPainter& p, const QRectF& clip, const FrameParams& frame) {
    m_rowsPainted = 0;
    p.fillRect(clip, QColor::fromRgba(m_palette.background));
    if (frame.terminal == nullptr || frame.visibleRows <= 0) {
        return;
    }
    const qreal ch = m_metrics.cellHeight;
    const int first = std::max(0, static_cast<int>(std::floor(clip.top() / ch)));
    const int last = std::min(frame.visibleRows - 1, static_cast<int>(std::floor((clip.bottom() - 0.01) / ch)));
    p.setRenderHint(QPainter::TextAntialiasing, true);
    for (int row = first; row <= last; ++row) {
        paintRow(p, frame, row);
        ++m_rowsPainted;
    }
    if (frame.showCursor) {
        paintCursor(p, frame);
    }
}

void PainterRenderer::paintRow(QPainter& p, const FrameParams& frame, int visibleRow) {
    const st::term::Terminal& term = *frame.terminal;
    const int cols = term.cols();
    const qreal cw = m_metrics.cellWidth;
    const qreal ch = m_metrics.cellHeight;
    const qreal y = visibleRow * ch;
    const std::int64_t lineId = frame.topLine + visibleRow;

    bool wrapped = false;
    std::span<const Cell> cells = term.line(lineId, m_scratch, wrapped);
    if (frame.decorator != nullptr) {
        m_overrides.assign(cells.size(), CellOverride{});
        if (frame.decorator->decorate(lineId, cells, term.clusters(), m_overrides)) {
            m_decorated.assign(cells.begin(), cells.end());
            for (std::size_t i = 0; i < m_decorated.size(); ++i) {
                const CellOverride& o = m_overrides[i];
                if (!o.active) continue;
                Cell& c = m_decorated[i];
                if (o.setForeground) c.fg = o.fg;
                if (o.bold) c.attrs |= st::term::attr::Bold;
                if (o.underline) c.attrs |= st::term::attr::Underline;
            }
            cells = std::span<const Cell>(m_decorated.data(), m_decorated.size());
        }
    }
    const auto cellAt = [&](int c) -> const Cell& {
        return static_cast<std::size_t>(c) < cells.size() ? cells[static_cast<std::size_t>(c)] : kBlankCell;
    };

    std::optional<std::pair<int, int>> selection;
    if (frame.selection != nullptr) {
        selection = frame.selection->columnsOn(lineId, cols);
    }
    const bool reverse = term.mode(Mode::ReverseVideo);
    const auto isSelected = [&](int c) { return selection && c >= selection->first && c <= selection->second; };
    const auto isSearchMatch = [&](int c) {
        if (!frame.searchMatch) return false;
        const auto& match = *frame.searchMatch;
        return (lineId > match.start.line || (lineId == match.start.line && c >= match.start.col)) &&
               (lineId < match.end.line || (lineId == match.end.line && c <= match.end.col));
    };
    const QRgb defaultBg = m_palette.background;

    // 1. Backgrounds, merged into runs of equal color.
    {
        int c = 0;
        while (c < cols) {
            const Cell& cell = cellAt(c);
            if (cell.isContinuation()) {
                ++c;
                continue;
            }
            const QRgb bg = resolve(cell, isSelected(c), reverse, isSearchMatch(c)).bg;
            int end = c + (cell.isWide() ? 2 : 1);
            while (end < cols) {
                const Cell& next = cellAt(end);
                if (resolve(next, isSelected(end), reverse, isSearchMatch(end)).bg != bg) {
                    break;
                }
                end += next.isWide() ? 2 : 1;
            }
            end = std::min(end, cols);
            if (bg != defaultBg) {
                p.fillRect(QRectF(c * cw, y, (end - c) * cw, ch), QColor::fromRgba(bg));
            }
            c = end;
        }
    }

    // 2. Text. ASCII cells with identical style are batched into one drawText.
    {
        QRgb runFg = 0;
        bool runBold = false;
        bool runItalic = false;
        int runStart = 0;
        int pendingSpaces = 0;
        bool active = false;
        m_run.clear();

        // Each run is clipped to its own cells (Phase 12): on the Windows platform a glyph's antialiased edge or side
        // bearing reached up to 3 pixels into the neighbouring cell (test_renderer::textUsesForegroundColor), drawing
        // over that cell's background (selection, search match, reverse video).
        p.save();
        const auto flush = [&] {
            if (active && !m_run.isEmpty()) {
                p.setFont(fontFor(runBold, runItalic));
                p.setPen(QColor::fromRgba(runFg));
                p.setClipRect(QRectF(runStart * cw, y, m_run.size() * cw, ch), Qt::ReplaceClip);
                p.drawText(QPointF(runStart * cw, y + m_metrics.baseline), m_run);
            }
            m_run.clear();
            pendingSpaces = 0;
            active = false;
        };

        int c = 0;
        while (c < cols) {
            const Cell& cell = cellAt(c);
            if (cell.isContinuation()) {
                ++c;
                continue;
            }
            const int w = cell.isWide() ? 2 : 1;
            const Colors rc = resolve(cell, isSelected(c), reverse, isSearchMatch(c));
            const bool blinkHidden = false;  // blinking text is rendered steady for now
            if (cell.isEmptyText() || rc.hidden || blinkHidden) {
                if (active) {
                    pendingSpaces += w;
                }
                c += w;
                continue;
            }
            const bool bold = (cell.attrs & attr::Bold) != 0;
            const bool italic = (cell.attrs & attr::Italic) != 0;
            const bool simple = cell.cp > 0x20 && cell.cp < 0x7F;
            if (simple) {
                if (active && runFg == rc.fg && runBold == bold && runItalic == italic) {
                    if (pendingSpaces > 0) {
                        m_run.append(QString(pendingSpaces, QLatin1Char(' ')));
                        pendingSpaces = 0;
                    }
                } else {
                    flush();
                    active = true;
                    runStart = c;
                    runFg = rc.fg;
                    runBold = bold;
                    runItalic = italic;
                }
                m_run.append(QChar(static_cast<char16_t>(cell.cp)));
            } else {
                flush();
                drawGlyph(p, cell, c * cw, y, rc.fg, term.clusters());
            }
            c += w;
        }
        flush();
        p.restore();
    }

    // 3. Underline and strikethrough, merged into runs.
    {
        const qreal px = 1.0 / m_metrics.devicePixelRatio;
        const qreal thickness = std::max(px, std::round(m_metrics.cellHeight * m_metrics.devicePixelRatio / 16.0) * px);
        const qreal underlineY = std::min(y + ch - thickness, y + m_metrics.baseline + std::max(px, m_metrics.descent / 2));
        const qreal strikeY = y + m_metrics.baseline - m_metrics.ascent * 0.3;
        int c = 0;
        while (c < cols) {
            const Cell& cell = cellAt(c);
            if (cell.isContinuation() || (cell.attrs & (attr::Underline | attr::Strike)) == 0) {
                ++c;
                continue;
            }
            const std::uint16_t flags = cell.attrs & (attr::Underline | attr::Strike);
            const QRgb color = resolve(cell, isSelected(c), reverse, isSearchMatch(c)).fg;
            int end = c + (cell.isWide() ? 2 : 1);
            while (end < cols) {
                const Cell& next = cellAt(end);
                if (next.isContinuation()) {
                    ++end;
                    continue;
                }
                if ((next.attrs & (attr::Underline | attr::Strike)) != flags ||
                    resolve(next, isSelected(end), reverse, isSearchMatch(end)).fg != color) {
                    break;
                }
                end += next.isWide() ? 2 : 1;
            }
            end = std::min(end, cols);
            if ((flags & attr::Underline) != 0) {
                p.fillRect(QRectF(c * cw, underlineY, (end - c) * cw, thickness), QColor::fromRgba(color));
            }
            if ((flags & attr::Strike) != 0) {
                p.fillRect(QRectF(c * cw, strikeY, (end - c) * cw, thickness), QColor::fromRgba(color));
            }
            c = end;
        }
    }
}

void PainterRenderer::paintCursor(QPainter& p, const FrameParams& frame) {
    const st::term::Terminal& term = *frame.terminal;
    const st::term::CursorState& cursor = term.cursor();
    const std::int64_t lineId = term.screenTopLine() + cursor.row;
    const int visibleRow = static_cast<int>(lineId - frame.topLine);
    if (visibleRow < 0 || visibleRow >= frame.visibleRows) {
        return;
    }
    const qreal cw = m_metrics.cellWidth;
    const qreal ch = m_metrics.cellHeight;
    const qreal x = cursor.col * cw;
    const qreal y = visibleRow * ch;
    const Cell& cell = term.screen().cell(cursor.row, cursor.col);
    const qreal width = cell.isWide() ? 2 * cw : cw;
    const qreal px = 1.0 / m_metrics.devicePixelRatio;
    const qreal bar = std::max(px, std::round(2.0 * m_metrics.devicePixelRatio) * px);
    const QColor color = QColor::fromRgba(m_palette.cursor);

    switch (cursor.shape) {
        case st::term::CursorShape::Block:
            if (frame.cursorFocused) {
                p.fillRect(QRectF(x, y, width, ch), color);
                if (!cell.isEmptyText()) {
                    drawGlyph(p, cell, x, y, m_palette.background, term.clusters());
                }
            } else {
                p.setPen(QPen(color, px));
                p.setBrush(Qt::NoBrush);
                p.drawRect(QRectF(x + px / 2, y + px / 2, width - px, ch - px));
            }
            break;
        case st::term::CursorShape::Underline:
            p.fillRect(QRectF(x, y + ch - bar, width, bar), color);
            break;
        case st::term::CursorShape::Bar:
            p.fillRect(QRectF(x, y, bar, ch), color);
            break;
    }
}

}  // namespace st::ui
