#pragma once

#include <QIcon>

class QPainter;
class QRectF;

namespace st::ui {

/// Installs the application's style once (later calls do nothing): the platform's own style, with the few marks whose
/// contrast it gets wrong in the dark colour scheme drawn by us (Phase 15: the float and close buttons of the docks and
/// the menu arrow of a tool button were about 1.4:1). Everything else is the platform style's.
void installAppStyle();

/// Simple line icons that take the colour of the current palette when they are painted, so they stay readable in both
/// colour schemes and follow a change at run time.
enum class ThemeMark {
    Close,
    Float,
    ArrowDown,
    ArrowUp,
    ArrowLeft,
    ArrowRight
};
[[nodiscard]] QIcon themeIcon(ThemeMark mark);
/// Draws one mark into `rect` with the painter's current pen colour.
void drawThemeMark(QPainter& painter, const QRectF& rect, ThemeMark mark);

}  // namespace st::ui
