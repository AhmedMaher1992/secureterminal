#pragma once

#include <QFont>
#include <QString>

namespace st::ui {

struct TerminalFontConfig {
    QString family;              // empty: pick a good monospace font
    qreal pointSize = 11.0;
    bool useBold = true;         // render bold text with a bold face
    bool useItalic = true;
    qreal lineSpacing = 1.0;     // multiplier applied to the font height

    friend bool operator==(const TerminalFontConfig&, const TerminalFontConfig&) = default;
};

// Geometry of one terminal cell, in logical (device-independent) pixels.
// Width and height are snapped to whole device pixels so cell edges are crisp
// at any device pixel ratio.
struct CellMetrics {
    qreal cellWidth = 8;
    qreal cellHeight = 16;
    qreal ascent = 13;
    qreal descent = 3;
    qreal baseline = 13;  // distance from the cell top to the text baseline
    qreal devicePixelRatio = 1;
};

// Picks the first installed fixed-pitch family from a preference list.
[[nodiscard]] QString defaultMonospaceFamily();

// Builds the QFont for a face (regular/bold/italic) from the config.
[[nodiscard]] QFont makeTerminalFont(const TerminalFontConfig& config, bool bold, bool italic);

// Measures the cell grid for a font at a device pixel ratio.
[[nodiscard]] CellMetrics measureCell(const TerminalFontConfig& config, qreal devicePixelRatio);

}  // namespace st::ui
