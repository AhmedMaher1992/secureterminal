#pragma once

#include <QPointer>
#include <QWidget>
#include <functional>
#include <vector>

#include "workspace/WorkspaceModel.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QToolButton;

namespace st::ui {

class CommandHistory;
class WorkspaceController;

/// View > Command Window: an editor whose text goes to one or several sessions (docs/productivity/commands.md). It sends through
/// each pane's send queue, so pacing, locks and password prompts are handled there. GUI thread.
class CommandWindow final : public QWidget {
    Q_OBJECT
public:
    enum class What { Everything, Selection, Line };
    enum class To { Active, Selected, Visible, All };

    CommandWindow(WorkspaceController& controller, CommandHistory& history, st::workspace::WindowId window, QWidget* parent = nullptr);

    /// The panes selected in Active Sessions.
    std::function<std::vector<st::workspace::PaneId>()> selectedPanes;
    /// Asked before something goes to more than one session; false: not sent. Default: yes (the main window asks once a run).
    std::function<bool(int panes)> confirmSeveral;

    [[nodiscard]] QPlainTextEdit* editor() const noexcept { return m_editor; }
    [[nodiscard]] QComboBox* what() const noexcept { return m_what; }
    [[nodiscard]] QComboBox* to() const noexcept { return m_to; }
    [[nodiscard]] QCheckBox* enter() const noexcept { return m_enter; }
    [[nodiscard]] QPushButton* sendButton() const noexcept { return m_send; }
    [[nodiscard]] QPushButton* immediateButton() const noexcept { return m_immediate; }
    [[nodiscard]] QLabel* state() const noexcept { return m_state; }
    void setWhat(What what);
    void setTo(To to);

    [[nodiscard]] std::vector<st::workspace::PaneId> targets() const;
    void send();
    /// Every key goes to the targets at once while this is on.
    void setImmediate(bool on);
    [[nodiscard]] bool immediate() const noexcept { return m_keys; }
    void refresh();

signals:
    void message(const QString& text);
    /// The user switched "Keep the history after exit" on or off.
    void storeHistoryRequested(bool on);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void showEvent(QShowEvent* event) override;

private:
    [[nodiscard]] QString textToSend() const;
    void browseHistory(int step);
    void fillHistoryMenu();
    void sendKeys(const QByteArray& bytes);

    WorkspaceController& m_controller;
    CommandHistory& m_history;
    st::workspace::WindowId m_window;
    QPlainTextEdit* m_editor = nullptr;
    QComboBox* m_what = nullptr;
    QComboBox* m_to = nullptr;
    QCheckBox* m_enter = nullptr;
    QPushButton* m_send = nullptr;
    QPushButton* m_immediate = nullptr;
    QToolButton* m_historyButton = nullptr;
    QLabel* m_state = nullptr;
    bool m_keys = false;
    qint64 m_escapeAt = 0;
    int m_at = -1;      // position in the history; -1: the text being written
    QString m_draft;
};

}  // namespace st::ui
