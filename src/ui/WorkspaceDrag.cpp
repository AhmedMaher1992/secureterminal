#include "ui/WorkspaceDrag.h"

#include <QApplication>
#include <QCoreApplication>
#include <QCursor>
#include <QDrag>
#include <QMimeData>
#include <QPainter>
#include <QPointer>
#include <QTimer>
#include <QWidget>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include "ui/WorkspaceController.h"

namespace st::ui {

namespace {

constexpr auto kMime = "application/x-securet-workspace-item";

std::function<void()>& pendingDrop() {
    static std::function<void()> action;
    return action;
}
std::function<WorkspaceDrag::Outcome(QDrag&)>& executor() {
    static std::function<WorkspaceDrag::Outcome(QDrag&)> run;
    return run;
}

WorkspaceDrag::Outcome execute(QDrag& drag) {
    if (executor()) return executor()(drag);
    const Qt::DropAction action = drag.exec(Qt::MoveAction);
    WorkspaceDrag::Outcome out;
    out.position = QCursor::pos();
#ifdef Q_OS_WIN
    // Windows reports a drop nobody took and a drag ended with Esc alike; after Esc the button is still held down.
    const int button = GetSystemMetrics(SM_SWAPBUTTON) != 0 ? VK_RBUTTON : VK_LBUTTON;
    out.cancelled = action == Qt::IgnoreAction && ((GetAsyncKeyState(button) & 0x8000) != 0 || (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0);
#else
    out.cancelled = action == Qt::IgnoreAction && (QGuiApplication::mouseButtons() & Qt::LeftButton) != 0;
#endif
    return out;
}

QPixmap picture(const QWidget* source, const QString& title) {
    const QFontMetrics metrics(QApplication::font());
    const QString text = metrics.elidedText(title, Qt::ElideMiddle, 260);
    const QSize size(metrics.horizontalAdvance(text) + 24, metrics.height() + 12);
    const qreal dpr = source->devicePixelRatioF();
    QPixmap pm(size * dpr);
    pm.setDevicePixelRatio(dpr);
    QPainter p(&pm);
    const QPalette palette = QApplication::palette();
    p.fillRect(QRect(QPoint(0, 0), size), palette.color(QPalette::ToolTipBase));
    p.setPen(palette.color(QPalette::Highlight));
    p.drawRect(0, 0, size.width() - 1, size.height() - 1);
    p.setPen(palette.color(QPalette::ToolTipText));
    p.setFont(QApplication::font());
    p.drawText(QRect(QPoint(0, 0), size), Qt::AlignCenter, text);
    return pm;
}

}  // namespace

std::unique_ptr<QMimeData> WorkspaceDrag::mimeFor(const DragItem& item) {
    auto mime = std::make_unique<QMimeData>();
    mime->setData(QLatin1String(kMime), QByteArray::number(QCoreApplication::applicationPid()) + (item.kind == DragItem::Kind::Tab ? " tab " : " pane ") +
                                            QByteArray::number(static_cast<qulonglong>(item.id)));
    return mime;
}

std::optional<DragItem> WorkspaceDrag::itemOf(const QMimeData* mime) {
    if (mime == nullptr || !mime->hasFormat(QLatin1String(kMime))) return std::nullopt;
    const QByteArray data = mime->data(QLatin1String(kMime));
    if (data.size() > 64) return std::nullopt;
    const QList<QByteArray> parts = data.split(' ');
    if (parts.size() != 3 || parts[0] != QByteArray::number(QCoreApplication::applicationPid())) return std::nullopt;
    if (parts[1] != "tab" && parts[1] != "pane") return std::nullopt;
    bool ok = false;
    const qulonglong id = parts[2].toULongLong(&ok);
    if (!ok || id == 0) return std::nullopt;
    return DragItem{parts[1] == "tab" ? DragItem::Kind::Tab : DragItem::Kind::Pane, id};
}

void WorkspaceDrag::onDrop(std::function<void()> action) { pendingDrop() = std::move(action); }

void WorkspaceDrag::setExecutor(std::function<Outcome(QDrag&)> run) { executor() = std::move(run); }

void WorkspaceDrag::run(QWidget* source, WorkspaceController& controller, const DragItem& item, const QString& title) {
    pendingDrop() = {};
    auto* drag = new QDrag(source);  // owned and deleted by Qt
    drag->setMimeData(mimeFor(item).release());
    drag->setPixmap(picture(source, title));
    drag->setHotSpot(QPoint(12, 8));
    QPointer<WorkspaceController> target(&controller);
    const Outcome outcome = execute(*drag);
    if (!target) return;
    std::function<void()> action = std::move(pendingDrop());
    pendingDrop() = {};
    if (!action && !outcome.cancelled && QApplication::topLevelAt(outcome.position) == nullptr) {
        action = [target, item, at = outcome.position] {
            target->setNextWindowPosition(at);
            if (item.kind == DragItem::Kind::Tab) target->moveTabToNewWindow(item.id);
            else target->movePaneToNewWindow(item.id);
            target->setNextWindowPosition(std::nullopt);
        };
    }
    if (!action) return;
    QTimer::singleShot(0, target, [action = std::move(action)] { action(); });
}

}  // namespace st::ui
