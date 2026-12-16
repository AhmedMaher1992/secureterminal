#pragma once

#include <QFrame>
#include <QPointer>
#include <QWidget>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ui/WorkspaceController.h"
#include "workspace/WorkspaceModel.h"

class QComboBox;
class QLabel;
class QPushButton;
class QTabWidget;
class QSplitter;

namespace st::ui {

class TerminalView;
class LockPanel;
class WorkspaceTabBar;
class ReconnectBar;
class ReconnectScheduler;
class LogonRunner;
class MacroRunner;
class SendQueue;

/// The strip above a pane whose tab has several: state, marks and title. It is the handle for dragging the pane, and its
/// context menu offers the pane's commands.
class PaneHeader : public QWidget {
    Q_OBJECT
public:
    explicit PaneHeader(QWidget* parent);
    void setContent(const QString& title, st::workspace::PaneStatus status, const PaneMarks& marks, const QColor& stripe);
    void setActive(bool active);
    [[nodiscard]] const QString& title() const noexcept { return m_title; }
    [[nodiscard]] QSize sizeHint() const override;

signals:
    void dragRequested();
    void menuRequested(const QPoint& globalPos);
    void clicked();

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;

private:
    QString m_title;
    st::workspace::PaneStatus m_status = st::workspace::PaneStatus::Idle;
    PaneMarks m_marks;
    QColor m_stripe;
    bool m_active = false;
    std::optional<QPoint> m_pressed;
};

/// Where a pane dropped on another one goes: the half of it nearest to the pointer.
struct DropSide {
    st::workspace::SplitDirection direction = st::workspace::SplitDirection::Vertical;
    bool before = false;
    [[nodiscard]] bool operator==(const DropSide&) const = default;
};
[[nodiscard]] DropSide dropSideFor(const QPoint& pos, const QSize& size);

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
    /// A scratchpad instead of a terminal.
    void setPadWidget(QWidget* pad);
    [[nodiscard]] QWidget* padWidget() const noexcept { return m_pad; }
    /// Lets go of the view (no parent, hidden) so it outlives this frame: the pane is shown somewhere else now.
    void releaseTerminalView();
    [[nodiscard]] PaneHeader* header() const noexcept { return m_header; }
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
    void setSendQueue(SendQueue* queue);
    /// "Receiving into ..." with Stop, and how it ended (docs/terminal/text-files.md).
    void setCapture(ActiveTerminal* terminal);
    [[nodiscard]] QWidget* captureBar() const noexcept { return m_captureBar; }
    [[nodiscard]] QPushButton* captureStop() const noexcept { return m_captureStop; }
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
    /// docs/security/locking.md. `panel`: the pane has a lock of its own, so it shows the way to unlock it: instead of the
    /// terminal when `hidden`, else as a strip above it. `locked`: by any lock; the bars above the terminal do nothing then.
    void setLock(WorkspaceController& controller, bool locked, bool panel, bool hidden, const QString& name);
    [[nodiscard]] LockPanel* lockPanel() const noexcept { return m_lockPanel; }

signals:
    void stopRecordingRequested();
    void shellChosen(const QString& spec);
    /// A pane of this application was dropped here.
    void paneDropped(st::workspace::PaneId dropped, st::ui::DropSide side);

protected:
    void paintEvent(QPaintEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dragMoveEvent(QDragMoveEvent* event) override;
    void dragLeaveEvent(QDragLeaveEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    st::workspace::PaneId m_pane;
    st::workspace::TabId m_tab;
    QPointer<TerminalView> m_view;
    QPointer<QWidget> m_pad;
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
    QWidget* m_captureBar = nullptr;
    QLabel* m_captureText = nullptr;
    QPushButton* m_captureStop = nullptr;
    QPointer<ActiveTerminal> m_captureOf;
    void refreshCapture();
    QWidget* m_sendBar = nullptr;
    QLabel* m_sendText = nullptr;
    QPushButton* m_sendCancel = nullptr;
    QPointer<SendQueue> m_sendQueue;
    QMetaObject::Connection m_sendConnection;
    QTimer m_sendDelay;  // nothing flashes up for what is over in a moment
    void refreshSend();
    QMetaObject::Connection m_macroConnection;
    void refreshMacro();
    QWidget* m_recordBar = nullptr;
    bool m_active = false;
    bool m_border = false;
    PaneHeader* m_header = nullptr;
    LockPanel* m_lockPanel = nullptr;
    bool m_lockHidden = false;
    QWidget* m_dropMark = nullptr;  // covers the half a dropped pane would get
    void showDropMark(const std::optional<DropSide>& side);
};

/// Renders one window of the workspace model: a QTabWidget with one page per tab and, inside it, nested QSplitters that mirror the
/// tab's split tree. It holds no workspace state of its own: widgets are rebuilt from the model, and the only things
/// flowing back are user gestures (tab selected/moved/closed, splitter dragged), which it reports to the controller.
/// Terminal views are never recreated; a rebuild only re-parents them into a new splitter tree.
class WorkspaceView : public QWidget {
    Q_OBJECT
public:
    /// `window`: the window whose tabs are shown (default: the one that is active now).
    explicit WorkspaceView(WorkspaceController& controller, QWidget* parent = nullptr, st::workspace::WindowId window = st::workspace::kNoId);
    ~WorkspaceView() override;

    [[nodiscard]] st::workspace::WindowId windowId() const noexcept { return m_window; }

    [[nodiscard]] QTabWidget* tabWidget() const noexcept { return m_tabs; }
    [[nodiscard]] st::workspace::TabId tabAt(int index) const;
    [[nodiscard]] QWidget* pageFor(st::workspace::TabId tab) const;
    [[nodiscard]] PaneFrame* frameFor(st::workspace::PaneId pane) const;
    [[nodiscard]] TerminalView* viewFor(st::workspace::PaneId pane) const;
    [[nodiscard]] QSplitter* rootSplitter(st::workspace::TabId tab) const;

signals:
    void tabContextMenuRequested(st::workspace::TabId tab, const QPoint& globalPos);
    void tabRenameRequested(st::workspace::TabId tab);
    void paneContextMenuRequested(st::workspace::PaneId pane, const QPoint& globalPos);
    /// "Stop and Review" on a pane's recording bar.
    void stopRecordingRequested();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;

private:
    [[nodiscard]] bool shows(st::workspace::TabId tab) const;
    void removePage(st::workspace::TabId tab);
    void updateHeader(st::workspace::PaneId pane);
    void updateLock(st::workspace::PaneId pane);
    void onTabAdded(st::workspace::TabId tab);
    void onShellChosen(const QString& spec);
    void onTabRemoved(st::workspace::TabId tab);
    void rebuild(st::workspace::TabId tab);
    void updateAppearance(st::workspace::TabId tab);
    void updateActiveFlags(st::workspace::TabId tab);
    QWidget* build(const st::workspace::LayoutNode& node, st::workspace::TabId tab);

    WorkspaceController& m_controller;
    st::workspace::WindowId m_window = st::workspace::kNoId;
    QTabWidget* m_tabs = nullptr;
    WorkspaceTabBar* m_bar = nullptr;
    std::unordered_map<st::workspace::TabId, QPointer<QWidget>> m_pages;
    std::unordered_map<st::workspace::PaneId, QPointer<PaneFrame>> m_frames;
    bool m_syncing = false;
};

}  // namespace st::ui
