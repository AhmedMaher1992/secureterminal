#pragma once

#include <QObject>
#include <QPointer>
#include <functional>

#include "ui/DialogParent.h"

class QDialog;

namespace st::ui {

/// What every question that can open on its own has to ask (docs/security/locking.md, "Questions"): host keys, passwords and
/// codes of a connection that is made again, "send the saved password in clear text", transfer offers, messages. While a
/// lock covers the place it belongs to, it is not shown, and a question that is open when the lock starts is closed. Neither
/// is an answer: the asker gets Held, keeps or ends what it was doing, and asks again when changed() says it may.
/// GUI thread only.
class LockWatch final : public QObject {
    Q_OBJECT
public:
    static LockWatch& instance();

    /// Whether the window that contains `widget` is locked (a pane's own lock is not a window's: ask the controller).
    [[nodiscard]] bool covers(const QWidget* widget) const;
    /// How many questions were held back so far. An asker behind a plain bool or string compares it before and after.
    [[nodiscard]] quint64 held() const noexcept { return m_held; }

    /// MainWindow says when its window is locked or unlocked; dialogs that are still open over it are cancelled.
    void setWindowLocked(QWidget* window, bool locked);
    /// The controller, after every change of a lock.
    void notify() { emit changed(); }

signals:
    /// A lock started or ended, or moved with its pane.
    void changed();

private:
    LockWatch() = default;
    friend bool askUnlessLocked(QDialog& dialog, const DialogParent& place);
    quint64 m_held = 0;
};

/// The main window that contains `widget` now; `otherwise` while it is in none.
[[nodiscard]] DialogParent windowOf(QWidget* widget, DialogParent otherwise = {});

/// exec() for a question that opened on its own. False: held by a lock, before it was shown or while it was open (its text
/// fields are emptied then). True: the user answered; read the dialog's result.
[[nodiscard]] bool askUnlessLocked(QDialog& dialog, const DialogParent& place);

/// Runs `action` now, or once the lock over `place` is gone. Not at all when `context` is destroyed first. For messages that
/// come on their own.
void whenUnlocked(QObject* context, const DialogParent& place, std::function<void()> action);

/// The answer to a question behind a callback: yes, no, or held by a lock (ask again later).
class GateAnswer {
public:
    GateAnswer(bool yes) : m_value(yes ? Value::Yes : Value::No) {}  // NOLINT(google-explicit-constructor): tests answer with a bool
    [[nodiscard]] static GateAnswer later() { return GateAnswer(Value::Later); }
    [[nodiscard]] bool yes() const noexcept { return m_value == Value::Yes; }
    [[nodiscard]] bool held() const noexcept { return m_value == Value::Later; }

private:
    enum class Value { No, Yes, Later };
    explicit GateAnswer(Value v) : m_value(v) {}
    Value m_value;
};

}  // namespace st::ui
