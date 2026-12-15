#pragma once

#include <QDialog>
#include <QTimer>
#include <QWidget>
#include <vector>

#include "ui/LockService.h"

class QCheckBox;
class QLabel;
class QLineEdit;
class QPushButton;

namespace st::ui {

class WorkspaceController;

/// "Locked", a password field and Unlock. Over a pane or a whole window when the output is hidden, as a strip above it
/// when it can be read.
class LockPanel : public QWidget {
    Q_OBJECT
public:
    LockPanel(WorkspaceController& controller, LockScope scope, std::uint64_t id, bool strip, QWidget* parent = nullptr);
    void setText(const QString& what);
    [[nodiscard]] QLineEdit* password() const noexcept { return m_password; }
    [[nodiscard]] QPushButton* unlockButton() const noexcept { return m_unlock; }
    [[nodiscard]] QLabel* message() const noexcept { return m_message; }
    void submit();

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    void refresh();
    WorkspaceController& m_controller;
    LockScope m_scope;
    std::uint64_t m_id;
    QLabel* m_text = nullptr;
    QLabel* m_message = nullptr;
    QLineEdit* m_password = nullptr;
    QPushButton* m_unlock = nullptr;
    QTimer m_wait;  // counts a wait down
};

/// Chooses the password of a lock and whether the output is hidden.
class LockDialog : public QDialog {
    Q_OBJECT
public:
    /// Pane scope: `panes`; window scope: `window`.
    LockDialog(WorkspaceController& controller, LockScope scope, std::vector<st::workspace::PaneId> panes, st::workspace::WindowId window, QWidget* parent = nullptr);
    [[nodiscard]] QLineEdit* password() const noexcept { return m_password; }
    [[nodiscard]] QLineEdit* repeat() const noexcept { return m_repeat; }
    [[nodiscard]] QCheckBox* hideOutput() const noexcept { return m_hide; }
    [[nodiscard]] QPushButton* lockButton() const noexcept { return m_lock; }
    [[nodiscard]] QLabel* hint() const noexcept { return m_hint; }

public slots:
    void accept() override;
    void reject() override;

private:
    void refresh();
    WorkspaceController& m_controller;
    LockScope m_scope;
    std::vector<st::workspace::PaneId> m_panes;
    st::workspace::WindowId m_window;
    bool m_locking = false;
    QLineEdit* m_password = nullptr;
    QLineEdit* m_repeat = nullptr;
    QCheckBox* m_hide = nullptr;
    QLabel* m_hint = nullptr;
    QPushButton* m_lock = nullptr;
};

}  // namespace st::ui
