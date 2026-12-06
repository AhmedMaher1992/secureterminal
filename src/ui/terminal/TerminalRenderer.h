#pragma once

#include <QPainter>
#include <QRectF>
#include <cstdint>
#include <optional>

#include "terminal/core/Selection.h"
#include "terminal/core/Terminal.h"
#include "ui/terminal/TerminalFont.h"
#include "ui/terminal/TerminalPalette.h"
#include "ui/terminal/TerminalSearchProvider.h"

namespace st::ui {

// Everything a renderer needs to draw one frame. The renderer only reads the
// terminal; it never mutates engine state.
struct FrameParams {
    const st::term::Terminal* terminal = nullptr;
    const st::term::Selection* selection = nullptr;
    std::optional<TerminalSearchMatch> searchMatch;
    std::int64_t topLine = 0;  // line id shown in the first visible row
    int visibleRows = 0;
    bool showCursor = false;   // cursor should be drawn this frame (mode, blink phase, position)
    bool cursorFocused = true; // filled cursor when focused, outline otherwise
};

// Drawing backend for a terminal viewport. The engine (parser/state/buffer)
// does not depend on any renderer, so this can be replaced, for example by a
// glyph-atlas / Qt RHI implementation, without touching the engine.
class TerminalRenderer {
public:
    virtual ~TerminalRenderer() = default;

    virtual void setFont(const TerminalFontConfig& config, qreal devicePixelRatio) = 0;
    virtual void setPalette(const TerminalPalette& palette) = 0;
    [[nodiscard]] virtual const TerminalFontConfig& fontConfig() const noexcept = 0;
    [[nodiscard]] virtual const CellMetrics& metrics() const noexcept = 0;
    [[nodiscard]] virtual const TerminalPalette& palette() const noexcept = 0;

    // Paints the rows intersecting `clip` (viewport coordinates). Rows outside
    // the clip are not touched, which is what makes dirty-row repaints cheap.
    virtual void paint(QPainter& painter, const QRectF& clip, const FrameParams& frame) = 0;
};

}  // namespace st::ui
