#pragma once

#include <QElapsedTimer>
#include <QMainWindow>
#include <QPointer>
#include <QTimer>
#include <functional>
#include <memory>
#include <unordered_map>
#include <array>
#include <vector>

#include "shell/ShellDiscovery.h"
#include "ssh/SshConfig.h"
#include "ui/OptionsDialog.h"
#include "ui/ShortcutRegistry.h"
#include "ui/WorkspaceController.h"
#include "workspace/WorkspaceModel.h"

namespace st::app {
class Settings;
}
namespace st::terminal {
class TerminalSession;
}
namespace st::sessions {
class SessionManager;
}
class QAction;
class QActionGroup;
class QDockWidget;
class QLabel;
class QMessageBox;
class QMenu;
class QTabWidget;
class QTableView;
class QToolBar;
namespace st::sftp {
class SftpTransferModel;
}

namespace st::conn {
class SerialTransport;
}
namespace st::sessions {
struct ImportBundle;
}

namespace st::ui {

class QuickConnectDialog;

class SessionBrowser;
class SftpBrowser;
class SftpController;
class ButtonBar;
class CommandPanel;
class CommandWindow;
class ConnectBar;
class ActiveSessionsPanel;
class LockPanel;
struct SnapshotContent;
class MacroEditorDialog;
class ForwardingController;
class ForwardingView;
class TerminalView;
class TerminalTransfer;
class WindowManager;
class WorkspaceView;

/// A main window: builds the UI, connects actions (see ShortcutRegistry) to the WorkspaceController and shows the tabs of
/// one window of the workspace. It owns no terminals and no workspace structure; the controller owns those and the
/// WorkspaceView renders them. What exists once for all windows is in the WindowManager, which the first window creates.
class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    /// The first window.
    explicit MainWindow(app::Settings& settings, QWidget* parent = nullptr);
    /// Another window (WindowManager).
    MainWindow(WindowManager& app, st::workspace::WindowId window);
    ~MainWindow() override;

    [[nodiscard]] WindowManager& app() noexcept { return *m_app; }
    [[nodiscard]] st::workspace::WindowId windowId() const noexcept { return m_window; }
    /// The active pane of this window (kNoId: no tab).
    [[nodiscard]] st::workspace::PaneId activePane() const;
    [[nodiscard]] st::workspace::TabId activeTab() const;

    [[nodiscard]] const std::vector<st::shell::ShellInfo>& shells() const noexcept { return m_shells; }
    [[nodiscard]] int tabCount() const;
    [[nodiscard]] st::terminal::TerminalSession* currentSession() const;
    [[nodiscard]] TerminalView* currentView() const;
    [[nodiscard]] WorkspaceController& controller() noexcept { return *m_controller; }
    [[nodiscard]] WorkspaceView* workspaceView() const noexcept { return m_view; }
    #ifdef ST_HAVE_SSH
    [[nodiscard]] SftpController& sftp() noexcept { return *m_sftp; }
    [[nodiscard]] QTabWidget* sftpTabs() const noexcept { return m_sftpTabs; }
    [[nodiscard]] QDockWidget* sftpDock() const noexcept { return m_sftpDock; }
    [[nodiscard]] ForwardingController& forwarding() noexcept { return *m_forwarding; }
    [[nodiscard]] QTabWidget* forwardingTabs() const noexcept { return m_fwdTabs; }
    [[nodiscard]] QDockWidget* forwardingDock() const noexcept { return m_fwdDock; }
    /// Terminal file transfers (X/Y/ZMODEM) of every pane.
    [[nodiscard]] QDockWidget* terminalTransfersDock() const noexcept { return m_xferDock; }
    [[nodiscard]] st::sftp::SftpTransferModel* terminalTransferModel() const noexcept;
    [[nodiscard]] QTableView* terminalTransferView() const noexcept { return m_xferView; }
    void cancelSelectedTerminalTransfers();
#endif
    [[nodiscard]] QAction* zmodemAutoDetectAction() const noexcept { return m_xferAutoDetect; }
    [[nodiscard]] QAction* action(ActionId id) const;
    /// The button bar (exists once a session manager is set).
    /// The first button bar; it also runs commands for the Command Manager and is there when no bar is shown.
    [[nodiscard]] ButtonBar* buttonBar() const noexcept { return m_buttonBar; }
    /// Folders of commands this window shows as bars, in order.
    [[nodiscard]] std::vector<std::string> buttonBars() const;
    void setButtonBars(const std::vector<std::string>& folders);
    [[nodiscard]] CommandPanel* commandPanel() const noexcept { return m_commandPanel; }
    [[nodiscard]] CommandWindow* commandWindow() const noexcept { return m_commandWindow; }
    [[nodiscard]] QDockWidget* commandManagerDock() const noexcept { return m_commandDock; }
    [[nodiscard]] QDockWidget* commandWindowDock() const noexcept { return m_commandWindowDock; }
    /// The main tool bar (Phase 12): New Tab, Quick Connect, SFTP, splits, Find.
    [[nodiscard]] QToolBar* mainToolBar() const noexcept { return m_mainToolBar; }
    [[nodiscard]] SessionBrowser* sessionBrowser() const noexcept { return m_browser; }
    [[nodiscard]] ConnectBar* connectBar() const noexcept { return m_connectBar; }
    [[nodiscard]] ActiveSessionsPanel* activeSessions() const noexcept { return m_activePanel; }
    [[nodiscard]] QDockWidget* activeSessionsDock() const noexcept { return m_activeDock; }
    /// Asks for a password and locks (the active pane, this window, or everything).
    void openLockDialog(LockScope scope, std::vector<st::workspace::PaneId> panes = {});
    /// The panel that unlocks this window; nullptr while neither it nor all windows are locked.
    [[nodiscard]] LockPanel* lockPanel() const noexcept { return m_lockPanel; }
    /// Brings a pane to the front, in whichever window it is (also one that is minimised or in the notification area).
    void showPaneAnywhere(st::workspace::PaneId pane);
    /// The dialog that previews and stores what an import found; false when it was cancelled.
    bool importBundle(st::sessions::ImportBundle bundle);
    void openCredentialSets();
    void importDelimitedText(const QString& path);
    void importPuttySessions();
    void importSecureCrt(const QString& path);
    /// SSH sessions of an import that have no user name: asks for one for all of them. False: cancelled.
    bool askForMissingUsers(st::sessions::ImportBundle& bundle, const QString& title);
    // Macros (Phase 10): recording of the active pane's typed input, then a review before anything is saved.
    void startMacroRecording();
    void stopMacroRecording();
    void reviewRecording(const RecordedMacro& recorded);
    void openMacroManager();
    /// Every action the command palette may offer (it shows only the enabled ones).
    [[nodiscard]] QList<QAction*> paletteActions() const;

    // Convenience launchers (each is one controller call; placement is a new tab).
    // spec is "cmd", "powershell", "pwsh" or a path; empty opens the configured default shell.
    bool openLocalShell(const QString& spec, const QString& workingDirectory = {});
    /// Phase 13: the first tab at start. When the shell cannot be found the tab still opens and shows the error with a
    /// choice of other shells (the loopback demo is diagnostics-only).
    void openFirstLocalShell(const QString& spec, const QString& workingDirectory = {});
    void openLoopbackDemo();
    bool openSsh(const st::ssh::SshSessionConfig& config);
    bool openSavedSession(const QString& sessionId, Placement placement = Placement::NewTab);
    // SFTP browser for the active SSH pane (saved or Quick Connect); a separate SSH connection, independent of the terminal.
    bool openSftpForActivePane();
    // Quick Connect dialog, optionally pre-filled from an ssh:// URI or user@host text.
    void quickConnect(const QString& prefill = {});
    void quickConnectOther(const QuickConnectDialog& dialog);

signals:
    /// The review of a recording is about to be shown (tests answer it).
    void macroReviewShown(st::ui::MacroEditorDialog* dialog);

public:

    void setDataDirectory(const QString& dir);
    // The manager is not owned and must outlive the window. nullptr leaves the application without persistence.
    void setSessionManager(st::sessions::SessionManager* manager);
    // Brings back the saved workspace (honours the startup setting); asks what to do about deleted saved sessions.
    RestoreReport restoreWorkspace();
    /// Offers the text of scratchpads that was not saved when Windows ended the last session (not modal for the
    /// application). nullptr: there is none.
    QMessageBox* offerScratchpadRecovery();
    /// Opens what is set to open at start (Sessions > Startup > Auto Sessions...).
    AutoStartReport openAutoSessions();
    /// Opens the windows and tabs of a saved snapshot next to what is open.
    RestoreReport openSnapshot(const QString& snapshotId);
    void saveSnapshot();
    void manageSnapshots();
    void openAutoStartDialog();
    /// File > Recent Connections, as it opens now (also called by tests).
    void fillRecentMenu();
    [[nodiscard]] QMenu* recentMenu() const noexcept { return m_recentMenu; }
    [[nodiscard]] QMenu* snapshotMenu() const noexcept { return m_snapshotMenu; }

    void runDemo(const QString& name);
    /// Shows the Demo menu and File > New Demo Terminal (hidden unless started with --diagnostics, Phase 11).
    void setDiagnosticsVisible(bool visible);
    [[nodiscard]] bool diagnosticsVisible() const noexcept;
    /// Help > About SecureTerminal.
    void showAbout();
    /// Tools > Options.
    void openOptions();
#ifdef ST_HAVE_SSH
    /// Tools > Generate SSH Key (Phase 12).
    void openKeyGenerator();
    /// Opens an SFTP browser for the saved session, appends the public key to ~/.ssh/authorized_keys over it, reports
    /// the result and offers to make the new key the session's key. GUI thread; nothing blocks.
    void installKeyOnSession(const QString& sessionId, const QString& publicKeyLine, const QString& privateKeyPath);
#endif
    /// Stores and applies values from the Options dialog (nothing needs a restart).
    void applyOptions(const st::ui::OptionsDialog::Values& values);
    void sendText(const QString& script);
    void startLargeOutput(int lines);
    void setStressEnabled(bool enabled);

    /// Refreshes the enabled and checked states of the actions (also called by tests).
    void updateActions();

    // ---- window state (Phase 15)
    /// Changes the native window in place (no new window, no flicker).
    void setAlwaysOnTop(bool on);
    [[nodiscard]] bool alwaysOnTop() const noexcept { return m_alwaysOnTop; }
    /// Hides the menu bar and the tool bars; tabs and the status bar (with the broadcast warning) stay.
    void setFullScreen(bool on);

    // ---- called by the WindowManager
    void showTerminalTransfers();
    /// Moves the SFTP browsers and forwardings of this window into `heir`'s docks.
    void handOverDocks(MainWindow& heir);
    /// The window is no longer part of the workspace: it closes (and deletes itself, unless it is the first one).
    void release();
    void storeLayout() const;
    void optionsChanged(const OptionsDialog::Values& values);

protected:
    void closeEvent(QCloseEvent* event) override;
    void changeEvent(QEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;

private:
    void build();
    /// Commands of this window act on this window, also when they are triggered while another one is active.
    void claim();
    [[nodiscard]] ActiveTerminal* currentTerminal() const;
    void reportVisibility();
    void fillMoveTabMenu(QMenu* menu, st::workspace::TabId tab);
    void fillMovePaneMenu(QMenu* menu, st::workspace::PaneId pane);
    /// Clone, move and window commands, for the context menus of tabs, pane headers and terminals.
    void addPaneCommands(QMenu* menu, st::workspace::PaneId pane, bool tabLevel);
    void showPaneMenu(st::workspace::PaneId pane, const QPoint& globalPos);
#ifdef ST_HAVE_SSH
    void addSftpTab(QWidget* browser, const QString& title);
    void addForwardingTab(QWidget* view, const QString& title);
#endif
    void buildActions();
    void buildMenus();
    void buildToolBar();
    void buildHelpMenu();
    void connectController();
    void updateStatus();
    void updateWindowTitle();
    void showTabMenu(st::workspace::TabId tab, const QPoint& globalPos);
    void promptRename(st::workspace::TabId tab);
    void openCommandPalette();
    void startLogging(st::terminal::TerminalSession* session = nullptr);
    void sendFile(bool binary);
    void receiveIntoFile();
    void toggleLoggingPause(st::terminal::TerminalSession* session = nullptr);
    void stopLogging(st::terminal::TerminalSession* session = nullptr);
    void setBroadcastModeFromUi(st::ui::BroadcastMode mode);
    void chooseBroadcastPanes();
    void produceLargeOutput();
    void produceStressFrame();
    QAction* addAction(ActionId id, std::function<void()> handler);
    /// The active pane's serial transport, or nullptr.
    [[nodiscard]] st::conn::SerialTransport* currentSerial() const;
    /// The active pane's file-transfer controller, or nullptr.
    [[nodiscard]] TerminalTransfer* currentTransfer() const;
    void buildTransfersDock();
    void applyShortcut(ActionId id);
    void openShortcutEditor();

    app::Settings& m_settings;
    std::unique_ptr<WindowManager> m_owned;  // the first window only
    WindowManager* m_app = nullptr;
    st::workspace::WindowId m_window = st::workspace::kNoId;
    bool m_released = false;
    bool m_alwaysOnTop = false;
    struct BeforeFullScreen {
        bool maximized = false;
        bool mainToolBar = true;
        bool buttonBar = true;
        bool connectBar = true;
    };
    std::optional<BeforeFullScreen> m_beforeFullScreen;
    QMenu* m_sessionsMenu = nullptr;
    std::vector<st::shell::ShellInfo> m_shells;
    WorkspaceController* m_controller = nullptr;
    WorkspaceView* m_view = nullptr;
    QLabel* m_status = nullptr;
    QMenu* m_newShellMenu = nullptr;
    QMenu* m_demoMenu = nullptr;
    QAction* m_demoTerminalAction = nullptr;
    QMenu* m_helpMenu = nullptr;
    QMenu* m_toolsMenu = nullptr;
    QAction* m_optionsAction = nullptr;
    std::array<QAction*, 3> m_startupActions{};  // Sessions > Startup (local terminal, empty, restore)
    st::sessions::SessionManager* m_manager = nullptr;
    SessionBrowser* m_browser = nullptr;
    QToolBar* m_mainToolBar = nullptr;
    QDockWidget* m_browserDock = nullptr;
#ifdef ST_HAVE_SSH
    SftpController* m_sftp = nullptr;
    ForwardingController* m_forwarding = nullptr;
    QDockWidget* m_fwdDock = nullptr;
    QTabWidget* m_fwdTabs = nullptr;
    QDockWidget* m_sftpDock = nullptr;
    QTabWidget* m_sftpTabs = nullptr;
    QDockWidget* m_xferDock = nullptr;
    QTableView* m_xferView = nullptr;
#endif
    QAction* m_xferAutoDetect = nullptr;
    ButtonBar* m_buttonBar = nullptr;
    std::vector<ButtonBar*> m_moreBars;
    [[nodiscard]] ButtonBar* makeButtonBar(const std::string& folder);
    void showButtonBars(bool visible);
    void chooseButtonBar(const std::string& folder, bool show);  // by the user: remembered for new windows
    void buildCommandDocks();
    /// The warning before something goes to several sessions, once a run. False: the user said no.
    bool confirmBroadcast();
    CommandPanel* m_commandPanel = nullptr;
    QDockWidget* m_commandDock = nullptr;
    CommandWindow* m_commandWindow = nullptr;
    QDockWidget* m_commandWindowDock = nullptr;
    ConnectBar* m_connectBar = nullptr;
    ActiveSessionsPanel* m_activePanel = nullptr;
    QDockWidget* m_activeDock = nullptr;
    void buildActiveSessionsDock();
    // docs/security/locking.md
    struct WindowLock {
        LockScope scope = LockScope::None;
        bool hidden = false;
        QByteArray state;                    // of docks and tool bars before
        QList<QPointer<QWidget>> disabled;   // meanwhile
        QList<QPointer<QWidget>> covered;    // hidden meanwhile
        QList<QAction*> actions;             // disabled meanwhile
    };
    WindowLock m_lock;
    LockPanel* m_lockPanel = nullptr;
    QToolBar* m_lockBar = nullptr;
    void updateWindowLock();
    void coverForLock();
    QMenu* m_recentMenu = nullptr;
    QMenu* m_snapshotMenu = nullptr;
    void fillSnapshotMenu();
    [[nodiscard]] SnapshotContent snapshotContent(bool thisWindowOnly) const;
    [[nodiscard]] WorkspaceController::MissingHandler missingSessionHandler();
    void openRecent(const st::sessions::RecentTarget& target);
    void editButton(const st::sessions::MacroButton& button);
    [[nodiscard]] std::optional<std::pair<std::string, QString>> activeSavedSession() const;
    std::unordered_map<int, QAction*> m_actions;
    QActionGroup* m_broadcastGroup = nullptr;
    std::array<QAction*, 5> m_broadcastActions{};

    QTimer m_statusTimer;
    QTimer m_largeTimer;
    QTimer m_stressTimer;
    QPointer<st::terminal::TerminalSession> m_largeTarget;
    int m_largeTotal = 0;
    int m_largeDone = 0;
    int m_stressFrame = 0;
    qint64 m_lastPainted = 0;
    QElapsedTimer m_fpsTimer;
    double m_fps = 0;
};

}  // namespace st::ui
