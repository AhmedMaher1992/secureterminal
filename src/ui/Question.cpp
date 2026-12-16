#include "ui/Question.h"

#include <QDialog>
#include <QLineEdit>
#include <QMainWindow>
#include <QMessageBox>
#include <QTimer>

#include "common/Logger.h"

namespace st::ui {

namespace {
constexpr const char* kLocked = "stWindowLocked";

// Cancels a dialog as the user would with Escape.
void cancel(QDialog* dialog) {
    for (auto* field : dialog->findChildren<QLineEdit*>()) field->clear();
    if (qobject_cast<QMessageBox*>(dialog) != nullptr) dialog->close();  // answers with its escape button
    else dialog->reject();
}
}  // namespace

bool DialogParent::locked() const { return m_locked ? m_locked() : LockWatch::instance().covers((*this)()); }

LockWatch& LockWatch::instance() {
    static LockWatch watch;
    return watch;
}

bool LockWatch::covers(const QWidget* widget) const {
    // Up to the main window: the window() of a floating dock is the dock itself.
    for (const QWidget* w = widget; w != nullptr; w = w->parentWidget()) {
        if (qobject_cast<const QMainWindow*>(w) != nullptr) return w->property(kLocked).toBool();
    }
    return false;
}

void LockWatch::setWindowLocked(QWidget* window, bool locked) {
    const bool before = window->property(kLocked).toBool();
    window->setProperty(kLocked, locked);
    if (!locked || before) return;
    const auto dialogs = window->findChildren<QDialog*>();
    for (const QPointer<QDialog> d : dialogs) {
        // The dialog that chose the password closes itself in a moment; what askUnlessLocked() runs, it closes itself.
        if (!d || !d->isVisible() || d->objectName() == QLatin1String("lockDialog") || d->property("stAsked").toBool()) continue;
        ST_INFO("lock", "a dialog that was open over a window that is locked now was cancelled");
        cancel(d);
    }
}

DialogParent windowOf(QWidget* widget, DialogParent otherwise) {
    return [widget = QPointer<QWidget>(widget), otherwise = std::move(otherwise)]() -> QWidget* {
        for (QWidget* w = widget; w != nullptr; w = w->parentWidget()) {
            if (qobject_cast<QMainWindow*>(w) != nullptr) return w;
        }
        return otherwise();
    };
}

bool askUnlessLocked(QDialog& dialog, const DialogParent& place) {
    LockWatch& watch = LockWatch::instance();
    if (place.locked()) {
        ++watch.m_held;
        return false;
    }
    bool held = false;
    dialog.setProperty("stAsked", true);
    QObject::connect(&watch, &LockWatch::changed, &dialog, [&] {
        if (held || !place.locked()) return;
        held = true;
        ++watch.m_held;
        for (auto* field : dialog.findChildren<QLineEdit*>()) field->clear();  // a half typed secret goes at once
        dialog.done(QDialog::Rejected);
    });
    dialog.exec();
    return !held;
}

void whenUnlocked(QObject* context, const DialogParent& place, std::function<void()> action) {
    if (!place.locked()) {
        action();
        return;
    }
    auto* link = new QObject(context);  // goes with the context, or after the action
    QObject::connect(&LockWatch::instance(), &LockWatch::changed, link, [link, place, action = std::move(action)] {
        if (place.locked()) return;
        // Later, and only once: the action may run an event loop of its own.
        QObject::disconnect(&LockWatch::instance(), nullptr, link, nullptr);
        QTimer::singleShot(0, link, [link, place, action] {
            QPointer<QObject> context = link->parent();
            link->deleteLater();
            if (context) whenUnlocked(context, place, action);
        });
    });
}

}  // namespace st::ui
