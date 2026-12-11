#pragma once

#include <QFrame>
#include <QPointer>
#include <QWidget>
#include <unordered_map>
#include <utility>
#include <vector>

#include "workspace/WorkspaceModel.h"

class QComboBox;
class QLabel;
class QPushButton;
class QTabWidget;
class QSplitter;

namespace st::ui {

class WorkspaceController;
class TerminalView;
class ReconnectBar;
class ReconnectScheduler;
class LogonRunner;
class MacroRunner;

/// Hosts one terminal view inside a split and draws the active-pane highlight.
class PaneFrame : public QFrame {
    Q_OBJECT
public:
    PaneFrame(st::workspace::PaneId pane, st::workspace::TabId tab, QWidget* parent);
    [[nodiscard]] st::workspace::PaneId paneId() const noexcept { return m_pane; }
    [[nodiscard]] st::workspace::TabId tabId() const noexcept { return m_tab; }
    [[nodiscard]] bool isActive() const noexcept { return m_active; }
    [[nodiscard]] TerminalView* terminalView() const noexcept { return m_view; }
    void setTerminalView(TerminalView* view);
    /// Shows the reconnect countdown above the terminal (nullptr hides it).
    void setReconnectScheduler(ReconnectScheduler* scheduler);
    [[nodiscard]] ReconnectBar* reconnectBar() const noexcept { return m_reconnectBar; }
    /// "Agent forwarded" indicator above the terminal while the remote host can use the user's agent.
    void setAgentForwarding(bool active, quint64 requests);
    /// Permanent while the connection is unencrypted (Telnet, raw TCP); there is no way to dismiss it.
    void setCleartext(bool unencrypted, const QString& description);
    [[nodiscard]] QLabel* cleartextIndicator() const noexcept { return m_cleartextIndicator; }
    [[nodiscard]] QLabel* agentIndicator() const noexcept { return m_agentIndicator; }
    /// Logon-action progress above the terminal (nullptr hides it once the script is done).
    void setLogonRunner(LogonRunner* runner);
    [[nodiscard]] QWidget* logonBar() const noexcept { return m_logonBar; }
    [[nodiscard]] QLabel* logonText() const noexcept { return m_logonText; }
    [[nodiscard]] QPushButton* logonCancel() const noexcept { return m_logonCancel; }
    /// The pane's macro: progress with Cancel while it runs, the reason when it stopped early (hidden after success).
    void setMacroRunner(MacroRunner* runner);
    [[nodiscard]] QWidget* macroBar() const noexcept { return m_macroBar; }
    [[nodiscard]] QLabel* macroText() const noexcept { return m_macroText; }
    [[nodiscard]] QPushButton* macroCancel() const noexcept { return m_macroCancel; }
    /// "Recording" indicator while typed input of this pane is captured into a macro.
    void setRecording(bool recording);
    [[nodiscard]] QWidget* recordBar() const noexcept { return m_recordBar; }
    /// Phase 13: the bar offered when a local shell could not be started (shells as display name and spec).
    void setShellChoices(const std::vector<std::pair<QString, QString>>& choices, bool show);
    [[nodiscard]] QWidget* shellBar() const noexcept { return m_shellBar; }
    [[nodiscard]] QComboBox* shellChoice() const noexcept { return m_shellChoice; }
    [[nodiscard]] QPushButton* shellStart() const noexcept { return m_shellStart; }
    void setActive(bool active, bool showBorder);

signals:
    void stopRecordingRequested();
    void shellChosen(const QString& spec);

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    st::workspace::PaneId m_pane;
    st::workspace::TabId m_tab;
    QPointer<TerminalView> m_view;
    ReconnectBar* m_reconnectBar = nullptr;
    QLabel* m_agentIndicator = nullptr;
    QLabel* m_cleartextIndicator = nullptr;
    QWidget* m_logonBar = nullptr;
    QLabel* m_logonText = nullptr;
    QPushButton* m_logonCancel = nullptr;
    QPointer<LogonRunner> m_logonRunner;
    QMetaObject::Connection m_logonConnection;
    void refreshLogon();
    QWidget* m_shellBar = nullptr;
    QComboBox* m_shellChoice = nullptr;
    QPushButton* m_shellStart = nullptr;
    QWidget* m_macroBar = nullptr;
    QLabel* m_macroText = nullptr;
    QPushButton* m_macroCancel = nullptr;
    QPointer<MacroRunner> m_macroRunner;
    QMetaObject::Connection m_macroConnection;
    void refreshMacro();
    QWidget* m_recordBar = nullptr;
    bool m_active = false;
    bool m_border = false;
};

/// Renders the workspace model: a QTabWidget with one page per tab and, inside it, nested QSplitters that mirror the
/// tab's split tree. It holds no workspace state of its own: widgets are rebuilt from the model, and the only things
/// flowing back are user gestures (tab selected/moved/closed, splitter dragged), which it reports to the controller.
/// Terminal views are never recreated; a rebuild only re-parents them into a new splitter tree.
class WorkspaceView : public QWidget {
    Q_OBJECT
public:
    explicit WorkspaceView(WorkspaceController& controller, QWidget* parent = nullptr);
    ~WorkspaceView() override;

    [[nodiscard]] QTabWidget* tabWidget() const noexcept { return m_tabs; }
    [[nodiscard]] st::workspace::TabId tabAt(int index) const;
    [[nodiscard]] QWidget* pageFor(st::workspace::TabId tab) const;
    [[nodiscard]] PaneFrame* frameFor(st::workspace::PaneId pane) const;
    [[nodiscard]] TerminalView* viewFor(st::workspace::PaneId pane) const;
    [[nodiscard]] QSplitter* rootSplitter(st::workspace::TabId tab) const;

signals:
    void tabContextMenuRequested(st::workspace::TabId tab, const QPoint& globalPos);
    void tabRenameRequested(st::workspace::TabId tab);
    /// "Stop and Review" on a pane's recording bar.
    void stopRecordingRequested();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void onTabAdded(st::workspace::TabId tab);
    void onShellChosen(const QString& spec);
    void onTabRemoved(st::workspace::TabId tab);
    void rebuild(st::workspace::TabId tab);
    void updateAppearance(st::workspace::TabId tab);
    void updateActiveFlags(st::workspace::TabId tab);
    QWidget* build(const st::workspace::LayoutNode& node, st::workspace::TabId tab);

    WorkspaceController& m_controller;
    QTabWidget* m_tabs = nullptr;
    std::unordered_map<st::workspace::TabId, QPointer<QWidget>> m_pages;
    std::unordered_map<st::workspace::PaneId, QPointer<PaneFrame>> m_frames;
    bool m_syncing = false;
};

}  // namespace st::ui
