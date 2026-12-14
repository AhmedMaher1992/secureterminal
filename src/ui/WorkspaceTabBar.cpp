#include "ui/WorkspaceTabBar.h"

#include <QDragEnterEvent>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>

#include "ui/TabMarks.h"
#include "ui/WorkspaceController.h"

namespace st::ui {

using namespace st::workspace;

namespace {
constexpr int kMarkSize = 16;
constexpr int kOpenTabAfterMs = 600;
constexpr int kLeaveBarBy = 24;  // pixels above or below the bar that turn reordering into dragging out

class MarksWidget final : public QWidget {
public:
    MarksWidget(PaneStatus status, const PaneMarks& marks, QWidget* parent) : QWidget(parent), m_status(status), m_marks(marks) {
        setObjectName(QStringLiteral("tabMarks"));
        setAttribute(Qt::WA_TransparentForMouseEvents);  // a click on the marks is a click on the tab
        setFixedSize(markSlots(marks) * kMarkSize, kMarkSize);
    }
    bool show(PaneStatus status, const PaneMarks& marks) {
        if (markSlots(marks) != markSlots(m_marks)) return false;
        if (status != m_status || marks != m_marks) {
            m_status = status;
            m_marks = marks;
            update();
        }
        return true;
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        marksIcon(m_status, m_marks).paint(&p, rect());
    }

private:
    PaneStatus m_status;
    PaneMarks m_marks;
};
}  // namespace

WorkspaceTabBar::WorkspaceTabBar(WorkspaceController& controller, std::function<TabId(int)> tabAtIndex, std::function<WindowId()> window,
                                 QWidget* parent)
    : QTabBar(parent), m_controller(controller), m_tabAt(std::move(tabAtIndex)), m_window(std::move(window)) {
    setAcceptDrops(true);
    m_hoverTimer.setSingleShot(true);
    m_hoverTimer.setInterval(kOpenTabAfterMs);
    connect(&m_hoverTimer, &QTimer::timeout, this, [this] {
        if (m_hovered >= 0 && m_hovered < count()) m_controller.activateTab(m_tabAt(m_hovered));
    });
}

void WorkspaceTabBar::setTabColor(int index, const QColor& color) {
    if (tabData(index).value<QColor>() == color) return;
    setTabData(index, color);  // moves along when the tab is reordered
    update(tabRect(index));
}

void WorkspaceTabBar::setMarks(int index, PaneStatus status, const PaneMarks& marks) {
    auto* old = static_cast<MarksWidget*>(tabButton(index, LeftSide));  // nothing else puts a widget there
    if (old != nullptr && old->show(status, marks)) return;
    setTabButton(index, LeftSide, new MarksWidget(status, marks, this));  // another width: the bar lays its tabs out again
    if (old != nullptr) old->deleteLater();
}

void WorkspaceTabBar::paintEvent(QPaintEvent* event) {
    QTabBar::paintEvent(event);
    QPainter p(this);
    for (int i = 0; i < count(); ++i) {
        const QColor color = tabData(i).value<QColor>();
        if (!color.isValid() || !isTabVisible(i)) continue;
        const QRect r = tabRect(i);
        p.fillRect(QRect(r.left() + 6, r.bottom() - 3, r.width() - 12, 3), color);
    }
    if (m_insertion >= 0) {
        const int x = count() == 0 ? 0 : m_insertion < count() ? tabRect(m_insertion).left() : tabRect(count() - 1).right();
        p.fillRect(QRect(qMax(0, x - 1), 0, 3, height()), palette().color(QPalette::Highlight));
    }
}

void WorkspaceTabBar::mousePressEvent(QMouseEvent* event) {
    m_pressed = kNoId;
    if (event->button() == Qt::LeftButton) {
        if (const int i = tabAt(event->position().toPoint()); i >= 0) m_pressed = m_tabAt(i);
    }
    QTabBar::mousePressEvent(event);
}

void WorkspaceTabBar::mouseMoveEvent(QMouseEvent* event) {
    const int y = event->position().toPoint().y();
    if (m_pressed != kNoId && (event->buttons() & Qt::LeftButton) != 0 && (y < -kLeaveBarBy || y > height() + kLeaveBarBy)) {
        const TabId tab = m_pressed;
        m_pressed = kNoId;
        // Ends Qt's own reordering first (it may hold the tab in a floating widget).
        QMouseEvent release(QEvent::MouseButtonRelease, event->position(), event->globalPosition(), Qt::LeftButton, Qt::NoButton, event->modifiers());
        QTabBar::mouseReleaseEvent(&release);
        WorkspaceDrag::run(this, m_controller, {DragItem::Kind::Tab, tab}, m_controller.tabTitle(tab));
        return;
    }
    QTabBar::mouseMoveEvent(event);
}

void WorkspaceTabBar::mouseReleaseEvent(QMouseEvent* event) {
    m_pressed = kNoId;
    QTabBar::mouseReleaseEvent(event);
}

int WorkspaceTabBar::insertionIndex(const QPoint& pos) const {
    for (int i = 0; i < count(); ++i) {
        if (pos.x() < tabRect(i).center().x()) return i;
    }
    return count();
}

void WorkspaceTabBar::setInsertion(int index) {
    if (m_insertion == index) return;
    m_insertion = index;
    update();
}

void WorkspaceTabBar::dragEnterEvent(QDragEnterEvent* event) {
    if (!WorkspaceDrag::itemOf(event->mimeData())) {
        event->ignore();
        return;
    }
    event->acceptProposedAction();
    setInsertion(insertionIndex(event->position().toPoint()));
}

void WorkspaceTabBar::dragMoveEvent(QDragMoveEvent* event) {
    const auto item = WorkspaceDrag::itemOf(event->mimeData());
    if (!item) {
        event->ignore();
        return;
    }
    event->acceptProposedAction();
    const QPoint pos = event->position().toPoint();
    setInsertion(insertionIndex(pos));
    const int over = item->kind == DragItem::Kind::Pane ? tabAt(pos) : -1;
    if (over == m_hovered) return;
    m_hovered = over;
    if (over >= 0 && over != currentIndex()) m_hoverTimer.start();
    else m_hoverTimer.stop();
}

void WorkspaceTabBar::dragLeaveEvent(QDragLeaveEvent* event) {
    setInsertion(-1);
    m_hovered = -1;
    m_hoverTimer.stop();
    QTabBar::dragLeaveEvent(event);
}

void WorkspaceTabBar::dropEvent(QDropEvent* event) {
    setInsertion(-1);
    m_hovered = -1;
    m_hoverTimer.stop();
    const auto item = WorkspaceDrag::itemOf(event->mimeData());
    if (!item) {
        event->ignore();
        return;
    }
    event->acceptProposedAction();
    int index = insertionIndex(event->position().toPoint());
    const WindowId window = m_window();
    WorkspaceController* c = &m_controller;
    if (item->kind == DragItem::Kind::Pane) {
        WorkspaceDrag::onDrop([c, item, window, index] { c->movePaneToNewTab(item->id, window, index); });
        return;
    }
    const Tab* tab = c->workspace().tab(item->id);
    if (tab == nullptr) return;
    if (tab->window == window) {
        // Counted without the tab itself: dropping it just behind its old place changes nothing.
        if (static_cast<std::size_t>(index) > c->workspace().tabIndex(tab->id).value_or(0)) --index;
        WorkspaceDrag::onDrop([c, item, index] { c->moveTab(item->id, index); });
    } else {
        WorkspaceDrag::onDrop([c, item, window, index] { c->moveTabToWindow(item->id, window, index); });
    }
}

}  // namespace st::ui
