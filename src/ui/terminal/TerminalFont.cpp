#include "ui/terminal/TerminalFont.h"

#include <QFontDatabase>
#include <QFontMetricsF>
#include <QStringList>
#include <cmath>

namespace st::ui {

QString defaultMonospaceFamily() {
    const QStringList preferred = {QStringLiteral("Cascadia Mono"), QStringLiteral("Consolas"),
                                   QStringLiteral("DejaVu Sans Mono"), QStringLiteral("Menlo"),
                                   QStringLiteral("Courier New")};
    const QStringList available = QFontDatabase::families();
    for (const QString& family : preferred) {
        if (available.contains(family)) {
            return family;
        }
    }
    return QFontDatabase::systemFont(QFontDatabase::FixedFont).family();
}

QFont makeTerminalFont(const TerminalFontConfig& config, bool bold, bool italic) {
    QFont font(config.family.isEmpty() ? defaultMonospaceFamily() : config.family);
    font.setPointSizeF(config.pointSize);
    font.setStyleHint(QFont::Monospace, QFont::PreferAntialias);
    font.setFixedPitch(true);
    font.setBold(bold && config.useBold);
    font.setItalic(italic && config.useItalic);
    return font;
}

CellMetrics measureCell(const TerminalFontConfig& config, qreal devicePixelRatio) {
    const qreal dpr = devicePixelRatio > 0 ? devicePixelRatio : 1.0;
    const QFont font = makeTerminalFont(config, false, false);
    const QFontMetricsF fm(font);

    CellMetrics m;
    m.devicePixelRatio = dpr;
    // Advance of a representative wide Latin glyph; monospace fonts agree on it.
    const qreal advance = fm.horizontalAdvance(QLatin1Char('M'));
    m.cellWidth = std::max(1.0, std::round(advance * dpr)) / dpr;
    const qreal glyphHeight = fm.ascent() + fm.descent();
    m.cellHeight = std::max(1.0, std::ceil(glyphHeight * config.lineSpacing * dpr)) / dpr;
    m.ascent = fm.ascent();
    m.descent = fm.descent();
    // Extra line spacing is split evenly above and below the glyphs.
    m.baseline = std::round(((m.cellHeight - glyphHeight) / 2.0 + m.ascent) * dpr) / dpr;
    return m;
}

}  // namespace st::ui
