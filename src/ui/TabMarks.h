#pragma once

#include <QColor>
#include <QIcon>
#include <QString>

#include "sessions/Model.h"
#include "ui/WorkspaceController.h"
#include "workspace/WorkspaceModel.h"

class QPainter;
class QRectF;

namespace st::ui {

// Marks on tabs and pane headers (docs/workspace/windows.md). Every state has its own shape, so nothing depends on
// seeing colours, and markText() says the same in words for the tooltip and the accessible name.

/// The connection state as a shape: filled disc (connected), half disc (connecting), ring (ended), cross (failed), dots
/// (waiting).
void drawState(QPainter& painter, const QRectF& rect, st::workspace::PaneStatus status);
enum class Mark { NewOutput, Idle, Locked, Document };
/// New output: "!"; idle: a clock; locked: a padlock; document: a sheet with lines, in place of a state. In the painter's pen colour.
void drawMark(QPainter& painter, const QRectF& rect, Mark mark);

/// The state, followed by the marks that apply, side by side. `actualSize` is as wide as the marks need, at most
/// kMaxMarkSlots squares.
inline constexpr int kMaxMarkSlots = 4;
[[nodiscard]] QIcon marksIcon(st::workspace::PaneStatus status, const PaneMarks& marks);
[[nodiscard]] int markSlots(const PaneMarks& marks);

/// "Connected, new output, idle for 12 minutes, locked, tab colour red".
[[nodiscard]] QString marksText(st::workspace::PaneStatus status, const PaneMarks& marks, st::sessions::TabColor color = st::sessions::TabColor::None);

[[nodiscard]] QString tabColorName(st::sessions::TabColor color);
/// The stripe's colour in the current theme; invalid for None.
[[nodiscard]] QColor tabColorValue(st::sessions::TabColor color);
[[nodiscard]] QIcon tabColorIcon(st::sessions::TabColor color);

}  // namespace st::ui
