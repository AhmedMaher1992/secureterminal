#pragma once

#include <QColor>
#include <QTabBar>
#include <QTabWidget>
#include <QTimer>
#include <functional>

#include "ui/WorkspaceController.h"
#include "ui/WorkspaceDrag.h"
#include "workspace/WorkspaceModel.h"

namespace st::ui {

/// The tab bar of a WorkspaceView: marks beside the state (as wide as they need), an optional colour stripe, and dragging
/// tabs out of the bar and tabs or panes into it. Reordering inside the bar stays Qt's own.
class WorkspaceTabBar final : public QTabBar {
    Q_OBJECT
public:
    WorkspaceTabBar(WorkspaceController& controller, std::function<st::workspace::TabId(int)> tabAtIndex,
                    std::function<st::workspace::WindowId()> window, QWidget* parent);

    void setTabColor(int index, const QColor& color);  // invalid: none
    /// State and marks left of the title. A small widget in the tab's left button slot: the style then keeps the space for
    /// it, whatever its width (an icon wider than it is high was painted over the title by the Windows 11 style).
    void setMarks(int index, st::workspace::PaneStatus status, const PaneMarks& marks);
    /// Where a drop at `pos` would put a tab: 0..count().
    [[nodiscard]] int insertionIndex(const QPoint& pos) const;

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dragLeaveEvent(QDragLeaveEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    void setInsertion(int index);

    WorkspaceController& m_controller;
    std::function<st::workspace::TabId(int)> m_tabAt;
    std::function<st::workspace::WindowId()> m_window;
    st::workspace::TabId m_pressed = st::workspace::kNoId;
    int m_insertion = -1;
    int m_hovered = -1;       // the tab a pane is held over; it opens after a moment
    QTimer m_hoverTimer;
};

/// QTabWidget only takes another tab bar from a subclass.
class WorkspaceTabs final : public QTabWidget {
public:
    explicit WorkspaceTabs(QWidget* parent) : QTabWidget(parent) {}
    void installBar(WorkspaceTabBar* bar) { setTabBar(bar); }
};

}  // namespace st::ui
