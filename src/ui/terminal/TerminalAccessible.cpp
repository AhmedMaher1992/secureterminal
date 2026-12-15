#include "ui/terminal/TerminalAccessible.h"

#include <QCoreApplication>

#include "ui/terminal/TerminalView.h"

namespace st::ui {

namespace {

QAccessibleInterface* factory(const QString& className, QObject* object) {
    if (object != nullptr && object->isWidgetType() && className == QLatin1String("st::ui::TerminalView")) {
        return new TerminalAccessible(static_cast<TerminalView*>(object));
    }
    return nullptr;
}

}  // namespace

TerminalAccessible::TerminalAccessible(TerminalView* view) : QAccessibleWidget(view, QAccessible::EditableText) {}

void TerminalAccessible::install() {
    static const bool installed = [] {
        QAccessible::installFactory(&factory);
        return true;
    }();
    (void)installed;
}

TerminalView* TerminalAccessible::view() const { return static_cast<TerminalView*>(widget()); }

void* TerminalAccessible::interface_cast(QAccessible::InterfaceType type) {
    if (type == QAccessible::TextInterface) return static_cast<QAccessibleTextInterface*>(this);
    return QAccessibleWidget::interface_cast(type);
}

QString TerminalAccessible::text(QAccessible::Text t) const {
    switch (t) {
        case QAccessible::Name: {
            const QString own = widget()->accessibleName();
            return own.isEmpty() ? QCoreApplication::translate("st::ui::TerminalView", "Terminal") : own;
        }
        case QAccessible::Description:
            if (view()->lock() == TerminalView::Lock::Hidden) return QCoreApplication::translate("st::ui::TerminalView", "Locked; the output is hidden.");
            return QCoreApplication::translate("st::ui::TerminalView", "Terminal output; the text shown on screen is readable here.");
        case QAccessible::Value: return view()->visibleText();
        default: return QAccessibleWidget::text(t);
    }
}

QAccessible::State TerminalAccessible::state() const {
    QAccessible::State s = QAccessibleWidget::state();
    s.readOnly = true;    // the accessibility API cannot change the screen; typing goes to the program in the terminal
    s.multiLine = true;
    return s;
}

void TerminalAccessible::selection(int, int* startOffset, int* endOffset) const {
    *startOffset = 0;
    *endOffset = 0;
}

int TerminalAccessible::cursorPosition() const { return view()->cursorTextOffset(); }

QString TerminalAccessible::text(int startOffset, int endOffset) const {
    const QString all = view()->visibleText();
    startOffset = std::clamp(startOffset, 0, static_cast<int>(all.size()));
    endOffset = endOffset < 0 ? static_cast<int>(all.size()) : std::clamp(endOffset, startOffset, static_cast<int>(all.size()));
    return all.mid(startOffset, endOffset - startOffset);
}

int TerminalAccessible::characterCount() const { return static_cast<int>(view()->visibleText().size()); }

QRect TerminalAccessible::characterRect(int offset) const {
    const QRect local = view()->characterRect(offset);
    return local.isNull() ? QRect() : QRect(view()->viewport()->mapToGlobal(local.topLeft()), local.size());
}

int TerminalAccessible::offsetAtPoint(const QPoint& point) const { return view()->textOffsetAt(view()->viewport()->mapFromGlobal(point)); }

QString TerminalAccessible::attributes(int offset, int* startOffset, int* endOffset) const {
    *startOffset = offset;
    *endOffset = offset + 1;
    return {};
}

}  // namespace st::ui
