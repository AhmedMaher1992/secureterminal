#pragma once

#include <QObject>
#include <QByteArray>
#include <QPoint>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "sessions/Model.h"
#include "shell/ShellDiscovery.h"
#include "ssh/Reconnect.h"
#include "conn/ConnConfig.h"
#include "ssh/SshConfig.h"
#include "ui/DialogParent.h"
#include "ui/LockService.h"
#include "ui/Question.h"
#include "ui/ScratchpadRecovery.h"
#include "ui/TerminalTransfer.h"
#include "workspace/WorkspaceModel.h"

class QMenu;
class QWidget;

namespace st::security {
class HostKeyStore;
}
namespace st::sessions {
class SessionManager;
}

namespace st::conn {
class SerialPort;
}

namespace st::ui {

class ActiveTerminal;
class Scratchpad;
class ReconnectScheduler;
struct FileSendOptions;
class LogonRunner;
class MacroRunner;
class MacroRecorder;

/// What a recording captured (MacroRecorder), for the review before it is saved.
struct RecordedMacro {
    std::vector<st::sessions::MacroStep> steps;
    int skippedSecretInputs = 0;  // answers typed at password or code prompts: never recorded
    int unknownKeys = 0;          // key sequences without a key name: left out
    bool full = false;            // the step limit was reached
    bool endedByLock = false;
    std::optional<std::string> sessionId;  // the recorded pane's saved session, if any
};

/// Where a launch puts its terminal.
enum class Placement {
    NewTab,       // a new top-level tab (default)
    CurrentPane,  // replaces the terminal of the active pane (the old one is closed)
    NewPane       // splits the active pane; the new pane is active
};

/// EntireWorkspace reaches the panes of the window in which the user types ("This Window" since there can be several);
/// AllWindows is a choice of its own, so a window hidden behind another never receives input by surprise.
enum class BroadcastMode { Disabled, ActivePane, SelectedPanes, EntireWorkspace, AllWindows };

/// What a tab or a pane header shows next to the connection state (docs/workspace/windows.md, "Marks on tabs").
struct PaneMarks {
    bool newOutput = false;  // output arrived since the pane was last visible
    int idleMinutes = 0;     // > 0: connected without output for at least the configured time
    bool locked = false;
    bool document = false;   // a scratchpad: there is no connection whose state could be shown
    [[nodiscard]] bool operator==(const PaneMarks&) const = default;
};

/// How many SSH connection attempts may be in flight at once; the rest wait in a FIFO queue (pane status "Queued").
struct LaunchPolicy {
    int maxConcurrentConnects = 4;
    int restoreIntervalMs = 0;  // delay between launches while restoring (0 = one per event-loop turn)
    /// A connection that takes longer (a host that does not answer, a prompt nobody has answered yet) no longer counts
    /// against the limit, so it cannot hold up the others. 0 = it counts until it ends.
    int slowConnectMs = 3000;
};

struct RestoreReport {
    bool attempted = false;
    bool skipped = false;          // nothing to restore, or the stored layout was unusable
    QString reason;
    int windows = 0;
    int tabs = 0;
    int panes = 0;
    int missingSessions = 0;       // panes whose saved session no longer exists
    int removedPanes = 0;
};

struct AutoStartReport {
    int sessions = 0;        // tabs opened for auto sessions (single ones and those of folders)
    int alreadyOpen = 0;     // brought back by the restored workspace before
    bool snapshot = false;   // a snapshot was opened, too
};

struct MissingSession {
    QString sessionId;
    QString title;
};
/// What to do with panes whose saved session was deleted (asked once per missing session).
enum class MissingAction { Remove, Keep, Rebind };
struct MissingDecision {
    MissingAction action = MissingAction::Keep;
    QString newSessionId;  // Rebind: the replacement saved session
};

/// Application-level owner of the workspace: it holds the logical model (workspace::Workspace), owns every
/// ActiveTerminal (one per pane id) and implements tab/pane creation, launch placement, closing, reconnect,
/// restoration and shutdown. Widgets (WorkspaceView) only render what it announces; MainWindow only wires actions.
/// GUI thread only. It never blocks on network or database work beyond the short SessionManager calls.
class WorkspaceController : public QObject {
    Q_OBJECT
public:
    enum class LogCommand { Start, TogglePause, Stop };
    Q_ENUM(LogCommand)
    explicit WorkspaceController(QObject* parent = nullptr);
    ~WorkspaceController() override;

    // ---- environment (not owned)
    void setSessionManager(st::sessions::SessionManager* manager);
    void setShells(std::vector<st::shell::ShellInfo> shells) { m_shells = std::move(shells); }
    [[nodiscard]] const std::vector<st::shell::ShellInfo>& shells() const noexcept { return m_shells; }
    void setDataDirectory(const QString& dir);
    /// The window a pane's dialogs open over (asked when a dialog opens; kNoId: no particular pane).
    void setDialogParent(std::function<QWidget*(st::workspace::PaneId)> parent) { m_dialogParent = std::move(parent); }
    void setDialogParent(QWidget* parent) {
        m_dialogParent = [parent](st::workspace::PaneId) { return parent; };
    }
    void setLaunchPolicy(LaunchPolicy policy) noexcept { m_policy = policy; }
    [[nodiscard]] const LaunchPolicy& launchPolicy() const noexcept { return m_policy; }
    // Direction used when a launch is placed into a NewPane (default: the new pane goes to the right).
    void setNewPaneDirection(st::workspace::SplitDirection direction) noexcept { m_newPaneDirection = direction; }

    // ---- launching. Return the pane id, or nullopt (with errorOccurred) when nothing could be created.
    std::optional<st::workspace::PaneId> openSaved(const QString& sessionId, Placement placement = Placement::NewTab);
    /// `keepFailedPane` (Phase 13, the first tab): when the shell cannot be found, the pane is created anyway and shows
    /// the error with a choice of other shells (switchShell) instead of returning nullopt.
    std::optional<st::workspace::PaneId> openLocal(const QString& spec, Placement placement = Placement::NewTab,
                                                   const QString& workingDirectory = {}, bool keepFailedPane = false);
    /// Phase 13: the shells that can be offered in place of one that failed: (display name, spec) pairs.
    [[nodiscard]] std::vector<std::pair<QString, QString>> shellChoices() const;
    /// Phase 13: a local-shell pane whose shell could not be started offers other shells.
    [[nodiscard]] bool offersShellChoice(st::workspace::PaneId pane) const;
    /// Phase 13: starts `spec` (a short name or a program path) in place of a local shell that failed, in the same pane.
    bool switchShell(st::workspace::PaneId pane, const QString& spec);
    std::optional<st::workspace::PaneId> openSsh(const st::ssh::SshSessionConfig& config, Placement placement = Placement::NewTab);
    std::optional<st::workspace::PaneId> openLoopback(Placement placement = Placement::NewTab);
    /// A pane with a text editor (docs/workspace/scratchpad.md); `file` empty: a new text.
    std::optional<st::workspace::PaneId> openScratchpad(const QString& file = {}, Placement placement = Placement::NewTab);
    [[nodiscard]] Scratchpad* scratchpad(st::workspace::PaneId pane) const;
    /// What a frame shows for the pane: its terminal's view or its scratchpad.
    [[nodiscard]] QWidget* paneWidget(st::workspace::PaneId pane) const;
    /// Text that was not saved, of every scratchpad, locked ones included (the end of the Windows session).
    [[nodiscard]] QList<RecoveredScratchpad> unsavedScratchpads() const;
    /// Where the program keeps its files.
    [[nodiscard]] QString dataDirectory() const;
    /// Asks about every scratchpad with changes that were not saved. False: the user cancelled.
    bool confirmCloseScratchpads();
    /// Quick Connect for the Phase 10 protocols (unsaved; nothing is stored, no secrets).
    std::optional<st::workspace::PaneId> openTelnet(const st::conn::TelnetConfig& config, Placement placement = Placement::NewTab);
    std::optional<st::workspace::PaneId> openRawTcp(const st::conn::RawTcpConfig& config, Placement placement = Placement::NewTab);
    std::optional<st::workspace::PaneId> openSerial(const st::conn::SerialConfig& config, Placement placement = Placement::NewTab);

    // ---- windows (Phase 15). Every window shows tabs of the one workspace; a move changes only where a pane is shown.
    /// A new, empty window (it becomes the active one); whoever shows windows creates the widget on windowOpened().
    std::optional<st::workspace::WindowId> openWindow();
    /// Where the window that is opened next should appear (a tab was dropped there); whoever creates it asks once.
    void setNextWindowPosition(std::optional<QPoint> position) { m_nextWindowPosition = position; }
    [[nodiscard]] std::optional<QPoint> nextWindowPosition() const noexcept { return m_nextWindowPosition; }
    /// Closes the window's tabs, then the window. The only window stays (it just loses its tabs).
    void closeWindow(st::workspace::WindowId window);
    /// The window the user works in now: launches go there.
    void setActiveWindow(st::workspace::WindowId window);
    /// Minimised or hidden windows show nothing: output in them counts as new.
    void setWindowVisible(st::workspace::WindowId window, bool visible);
    /// Moves keep the pane ids, the terminals and everything that belongs to the connections. A window that loses its
    /// last tab this way is closed, unless it is the only one.
    bool moveTabToWindow(st::workspace::TabId tab, st::workspace::WindowId window, std::optional<int> index = std::nullopt);
    bool moveTabToNewWindow(st::workspace::TabId tab);
    bool movePaneToNewTab(st::workspace::PaneId pane, st::workspace::WindowId window = st::workspace::kNoId, std::optional<int> index = std::nullopt);
    bool movePaneToNewWindow(st::workspace::PaneId pane);
    bool movePaneNextTo(st::workspace::PaneId pane, st::workspace::PaneId target, st::workspace::SplitDirection direction, bool before = false);

    enum class CloneTo { NewTab, Split, NewWindow };
    /// A second connection to the same target: the saved session, the Quick Connect configuration (which never holds a
    /// secret) or the local shell. Authentication runs again by the usual rules. nullopt: nothing to clone.
    std::optional<st::workspace::PaneId> clone(st::workspace::PaneId pane, CloneTo where);
    [[nodiscard]] bool canClone(st::workspace::PaneId pane) const;

    // ---- locks (docs/security/locking.md). Every command below that writes into a pane or changes it asks isLocked() itself,
    // so nothing that uses this class can bypass a lock by forgetting to ask.
    [[nodiscard]] LockService& locks() noexcept { return *m_locks; }
    /// The outermost lock that covers the pane.
    [[nodiscard]] LockScope lockScope(st::workspace::PaneId pane) const;
    [[nodiscard]] bool isLocked(st::workspace::PaneId pane) const { return lockScope(pane) != LockScope::None; }
    /// Locked, and at least one of its locks hides the output.
    [[nodiscard]] bool isOutputHidden(st::workspace::PaneId pane) const;
    /// Window: the lock of this window or of all.
    [[nodiscard]] LockScope windowLockScope(st::workspace::WindowId window) const;
    [[nodiscard]] bool isWindowOutputHidden(st::workspace::WindowId window) const;
    /// The place of the pane's questions: the window that shows it, and held back while any lock covers the pane.
    [[nodiscard]] DialogParent questionPlace(st::workspace::PaneId pane);
    /// A lock kept a question of this pane's connection back (host key, password, code): it connects again after unlocking.
    [[nodiscard]] bool waitsForUnlock(st::workspace::PaneId pane) const { return m_heldPanes.count(pane) != 0; }
    [[nodiscard]] bool hasLocks() const noexcept { return m_allLock.lock != nullptr || !m_windowLocks.empty() || !m_paneLocks.empty(); }

    [[nodiscard]] PaneMarks marks(st::workspace::PaneId pane) const;
    /// The marks of a tab: any pane's new output and lock, and idle when every connected pane is.
    [[nodiscard]] PaneMarks tabMarks(st::workspace::TabId tab) const;
    /// Minutes without output after which a connected pane counts as idle (0 = never).
    void setIdleMinutes(int minutes);
    /// One round of the once-a-second check (called by its timer; tests call it with their own clock).
    void updateMarks(std::int64_t nowMs);
    /// The colour chosen in the pane's saved session.
    [[nodiscard]] st::sessions::TabColor paneColor(st::workspace::PaneId pane) const;

    // ---- tabs and panes
    /// Splits the active pane; the new pane holds a new default local terminal.
    std::optional<st::workspace::PaneId> splitActivePane(st::workspace::SplitDirection direction);
    void closePane(st::workspace::PaneId pane);
    void closeActivePane();
    void closeTab(st::workspace::TabId tab);
    void closeOtherTabs(st::workspace::TabId keep);
    void closeTabsToLeft(st::workspace::TabId tab);
    void closeTabsToRight(st::workspace::TabId tab);
    void closeAllTabs(st::workspace::WindowId window = st::workspace::kNoId);  // default: of the active window
    bool reopenClosedTab();
    [[nodiscard]] bool canReopenClosedTab() const noexcept { return !m_closedTabs.empty(); }
    void activateTab(st::workspace::TabId tab);
    void activateNextTab(bool forward);
    void activateTabAt(int index);
    bool moveTab(st::workspace::TabId tab, int newIndex);
    void focusPane(st::workspace::PaneId pane);
    void focusNextPane(bool forward);
    void renameTab(st::workspace::TabId tab, const QString& title);
    void setSplitRatio(st::workspace::TabId tab, st::workspace::SplitId split, double ratio);
    /// Manual reconnect: a fresh runtime session in the same pane (the saved session is re-read and its secret reloaded).
    bool reconnect(st::workspace::PaneId pane);
    [[nodiscard]] bool canReconnect(st::workspace::PaneId pane) const;
    /// Automatic reconnect state of a pane (saved SSH sessions whose reconnect mode is not Off), else nullptr.
    /// Attempts continue in the same terminal, so the screen and scrollback survive; they go through the connect queue.
    [[nodiscard]] ReconnectScheduler* reconnectScheduler(st::workspace::PaneId pane) const;
    /// The logon actions of a pane's current login (saved SSH sessions that have any), else nullptr.
    [[nodiscard]] LogonRunner* logonRunner(st::workspace::PaneId pane) const;
    /// Seed for the jitter of schedulers created from now on (tests); random by default.
    void setReconnectSeed(std::optional<std::uint64_t> seed) noexcept { m_reconnectSeed = seed; }
    /// Timing (delays, factor, jitter) of reconnects; mode and attempt cap always come from the saved session.
    void setReconnectTiming(const st::ssh::ReconnectSettings& timing) noexcept { m_reconnectTiming = timing; }
    /// Asked before a logon action sends the saved secret over an unencrypted connection (Telnet, raw TCP). Arguments:
    /// the session name and the connection ("Telnet to host:23"). Default: a warning dialog whose default is "Don't send".
    using CleartextSecretConfirmation = std::function<bool(const QString& session, const QString& connection)>;
    /// Tests: serial panes open ports made by this factory instead of the Win32 COM port.
    void setSerialPortFactory(std::function<std::unique_ptr<st::conn::SerialPort>()> factory) { m_serialPorts = std::move(factory); }
    void setCleartextSecretConfirmation(CleartextSecretConfirmation confirm) { m_confirmCleartextSecret = std::move(confirm); }
    /// File transfers (X/Y/ZMODEM): the questions every terminal asks, and ZMODEM auto-detection (offers only).
    void setTransferDialogs(TerminalTransferDialogs dialogs);
    /// The same per pane, so a question opens over the window the pane is in.
    void setTransferDialogsFactory(std::function<TerminalTransferDialogs(st::workspace::PaneId)> factory);
    void setTransferAutoDetect(bool on);
    [[nodiscard]] bool transferAutoDetect() const noexcept { return m_transferAutoDetect; }
    void setBroadcastMode(BroadcastMode mode);
    void setBroadcastPanes(std::vector<st::workspace::PaneId> panes);
    [[nodiscard]] BroadcastMode broadcastMode() const noexcept { return m_broadcastMode; }
    [[nodiscard]] std::vector<st::workspace::PaneId> broadcastPanes() const;
    void routeKeyboardInput(st::workspace::PaneId source, const QByteArray& bytes);
    void routePasteInput(st::workspace::PaneId source, const QString& text);
    /// How fast generated input is sent into the pane: its saved session's values, otherwise the default session's.
    [[nodiscard]] st::sessions::SendPacing sendPacing(st::workspace::PaneId pane) const;

    // ---- macros and buttons (Phase 10). Each pane runs at most one macro; it only ever writes to its own pane.
    /// Starts `macro` in each target pane. Refused for a pane that is not connected, where a file transfer is running
    /// or a macro is already running; `refused` receives one line per refused pane. Returns how many started.
    /// Several targets are the caller's explicit choice (the UI asks, with the broadcast warning).
    int runMacro(const st::sessions::Macro& macro, const std::vector<st::workspace::PaneId>& targets, QStringList* refused = nullptr);
    /// Sends a button's text to each target pane (refused while a file transfer runs there). Returns how many got it.
    int sendButtonText(const QString& text, bool appendEnter, const std::vector<st::workspace::PaneId>& targets,
                       QStringList* refused = nullptr);
    /// Sends `text` (its line ends as Enter) into each pane's send queue. For commands and the command window.
    struct SendReport {
        int sent = 0;
        QStringList refused;          // one line per pane that got nothing, with the reason
        bool atSecretPrompt = false;  // a target asked for a password or code at that moment: never goes into a history
    };
    SendReport sendText(const QString& text, const QString& what, const std::vector<st::workspace::PaneId>& targets);
    /// A text or binary file into one pane, through its send queue (docs/terminal/text-files.md). False: refused, with a message.
    bool sendFile(st::workspace::PaneId pane, const QString& path, const FileSendOptions& options);
    /// What the pane shows goes into a file until stopCapture(), the end of the connection or of the pane.
    bool startCapture(st::workspace::PaneId pane, const QString& path, bool plain);
    void stopCapture(st::workspace::PaneId pane);
    /// Connected, not locked, and no file transfer owns it.
    [[nodiscard]] bool canSendTo(st::workspace::PaneId pane) const;
    /// The panes of the tabs that are in front, in every window that is not minimised; only those canSendTo() allows.
    [[nodiscard]] std::vector<st::workspace::PaneId> visiblePanes() const;
    /// Keys for several panes at once, by the rules of broadcast input: while one of them asks for a password, only `front`
    /// gets them.
    void routeKeysTo(st::workspace::PaneId front, const std::vector<st::workspace::PaneId>& targets, const QByteArray& bytes);
    [[nodiscard]] MacroRunner* macroRunner(st::workspace::PaneId pane) const;
    void cancelMacro(st::workspace::PaneId pane, const QString& why = {});
    /// Connected panes in display order with a title for each (for the target choice).
    [[nodiscard]] std::vector<std::pair<st::workspace::PaneId, QString>> livePanes() const;
    // ---- for the Active Sessions panel (docs/sessions/session-manager.md)
    /// The saved session's name; for other panes the title.
    [[nodiscard]] QString paneName(st::workspace::PaneId pane) const;
    /// Where the pane leads, as it was when it connected: "user@host", "COM3 9600 8N1", "powershell".
    [[nodiscard]] QString paneTarget(st::workspace::PaneId pane) const;
    /// How long the connection has lasted, or lasted before it ended; -1: there was none.
    [[nodiscard]] qint64 connectedSeconds(st::workspace::PaneId pane) const;
    [[nodiscard]] bool canDisconnect(st::workspace::PaneId pane) const;
    /// Ends the connection (or the attempt) and keeps the pane with its screen. No automatic reconnect follows.
    void disconnectPane(st::workspace::PaneId pane);
    /// Records what the user types into `pane` (keyboard and paste) until stopRecording(). Input at a password or
    /// verification-code prompt is never recorded. False when a recording runs already or the pane is not live.
    bool startRecording(st::workspace::PaneId pane);
    [[nodiscard]] bool isRecording() const noexcept { return m_recorder != nullptr; }
    [[nodiscard]] std::optional<st::workspace::PaneId> recordingPane() const noexcept { return m_recordingPane; }
    /// Ends the recording and returns what it captured (nullopt when none was running). Nothing is saved here.
    std::optional<RecordedMacro> stopRecording();
    /// What a lock ended, once (nullopt while the pane is still locked). Follows recordingEndedByLock().
    std::optional<RecordedMacro> takeLockedRecording();

    // ---- persistence and lifecycle
    using MissingHandler = std::function<MissingDecision(const MissingSession&)>;
    /// Adds what only the window itself knows (position, always on top) to its part of a snapshot.
    using WindowStateSource = std::function<void(st::workspace::WindowId, st::workspace::WindowSnapshot&)>;
    void setWindowStateSource(WindowStateSource source) { m_windowState = std::move(source); }
    [[nodiscard]] st::workspace::WorkspaceSnapshot snapshotWorkspace() const;
    bool saveWorkspace();
    RestoreReport restoreWorkspace(const MissingHandler& handler = {});
    /// Opens every window and tab of a snapshot next to what is open (an empty active window is used for the first one).
    RestoreReport openSnapshot(st::workspace::WorkspaceSnapshot snapshot, const MissingHandler& handler = {});
    /// Opens what is set to open at start (docs/workspace/startup.md). Every tab appears at once; the connections start one
    /// per event-loop turn, so nothing waits for anything else.
    AutoStartReport openAutoSessions(const MissingHandler& handler = {});
    /// Remember the targets of Quick Connect panes that connected (File > Recent Connections).
    void setRememberRecent(bool on) noexcept { m_rememberRecent = on; }
    /// Stops accepting launches and asks every terminal to stop (non-blocking). Idempotent.
    void shutdown();
    /// Destroys every terminal (after shutdown()). The workspace becomes empty and no signals are emitted.
    void destroyAllTerminals();
    [[nodiscard]] bool isShuttingDown() const noexcept { return m_shuttingDown; }

    // ---- queries
    [[nodiscard]] const st::workspace::Workspace& workspace() const noexcept { return m_ws; }
    [[nodiscard]] ActiveTerminal* terminal(st::workspace::PaneId pane) const;
    [[nodiscard]] ActiveTerminal* activeTerminal() const;
    [[nodiscard]] int terminalCount() const noexcept { return static_cast<int>(m_terminals.size()); }
    [[nodiscard]] int queuedLaunches() const noexcept { return static_cast<int>(m_queue.size()); }
    [[nodiscard]] int pendingRestoreLaunches() const noexcept { return static_cast<int>(m_restoreQueue.size()); }
    [[nodiscard]] QString tabTitle(st::workspace::TabId tab) const;
    /// 1-based position of a window, for texts that name it.
    [[nodiscard]] int windowNumber(st::workspace::WindowId window) const;
    /// The host-key store terminals use; SFTP browsers share it (one trust database, one policy).
    [[nodiscard]] std::shared_ptr<st::security::HostKeyStore> hostKeyStore() { return hostKeys(); }
    /// The unsaved SSH configuration of a Quick Connect pane (never contains secrets); nullopt for any other pane.
    [[nodiscard]] std::optional<st::ssh::SshSessionConfig> unsavedSshConfig(st::workspace::PaneId pane) const;
    /// Application-level default profile, or built-in defaults without a session manager.
    [[nodiscard]] st::sessions::TerminalProfile defaultProfile() const;

signals:
    /// Something was locked or unlocked.
    void locksChanged();
    void windowOpened(st::workspace::WindowId window);
    void windowClosed(st::workspace::WindowId window);
    /// A restored window's stored position and flags (after windowOpened and before its tabs appear).
    void windowStateRestored(st::workspace::WindowId window, const st::workspace::WindowSnapshot& state);
    void activeWindowChanged(st::workspace::WindowId window);
    /// The tab (with its terminals, untouched) left one window for another; emitted once the model has changed.
    void tabWindowChanged(st::workspace::TabId tab, st::workspace::WindowId from, st::workspace::WindowId to);
    void paneMarksChanged(st::workspace::PaneId pane);
    /// The terminal's context menu is about to open: the window adds its commands.
    void paneMenuRequested(st::workspace::PaneId pane, QMenu* menu);
    /// The pane's own menu asked for terminal logging.
    void loggingRequested(st::workspace::PaneId pane, st::ui::WorkspaceController::LogCommand command);
    /// The pane's connection is (or is no longer) unencrypted; `description` is the permanent indicator's text.
    void paneSecurityChanged(st::workspace::PaneId pane, bool unencrypted, const QString& description);
    void tabAdded(st::workspace::TabId tab);
    void tabRemoved(st::workspace::TabId tab);
    void tabMoved(st::workspace::TabId tab, int index);
    void layoutChanged(st::workspace::TabId tab);                      // split tree or pane set changed
    void activeTabChanged(st::workspace::TabId tab);
    void activePaneChanged(st::workspace::TabId tab, st::workspace::PaneId pane);
    void tabAppearanceChanged(st::workspace::TabId tab);               // title or status
    void paneStatusChanged(st::workspace::PaneId pane, st::workspace::PaneStatus status);
    void message(const QString& text);                                  // short status-bar text
    void errorOccurred(const QString& text);
    void broadcastModeChanged(st::ui::BroadcastMode mode);
    void broadcastInputSuppressed(const QString& reason);
    void reconnectStateChanged(st::workspace::PaneId pane);
    void agentForwardingChanged(st::workspace::PaneId pane, bool active, quint64 requests);
    void logonStateChanged(st::workspace::PaneId pane);  // a scheduler appeared, vanished or changed phase
    void macroStateChanged(st::workspace::PaneId pane);  // a macro started, progressed or ended in the pane
    void recordingChanged(bool recording, st::workspace::PaneId pane);
    /// A recording that a lock ended can be reviewed now: nothing covers its pane any more (takeLockedRecording()).
    void recordingEndedByLock(st::workspace::PaneId pane);
    /// A pane's file transfer started, progressed or ended (for the Terminal Transfers panel).
    void transferProgress(st::workspace::PaneId pane, const st::sftp::TransferProgress& progress);
    void transferActiveChanged(st::workspace::PaneId pane, bool active);

private:
    friend class LockService;  // only it can unlock, after it checked the password
    using LockPtr = std::shared_ptr<const st::security::PasswordLock>;
    struct Lock {
        LockPtr lock;
        bool hideOutput = true;
    };
    void applyPaneLock(st::workspace::PaneId pane, const LockPtr& lock, bool hideOutput);
    void applyWindowLock(st::workspace::WindowId window, const LockPtr& lock, bool hideOutput);
    void applyLockAll(const LockPtr& lock, bool hideOutput);
    [[nodiscard]] LockPtr lockFor(LockScope scope, std::uint64_t id) const;
    /// Does nothing when the lock was replaced meanwhile.
    void releaseLock(LockScope scope, std::uint64_t id, const LockPtr& lock);
    void updateLocks();
    void updateLock(st::workspace::PaneId pane);
    /// True (and a message) when the pane is locked: the command must not be carried out.
    bool refuse(st::workspace::PaneId pane);
    [[nodiscard]] bool tabLocked(st::workspace::TabId tab) const;
    std::unordered_map<st::workspace::PaneId, Lock> m_paneLocks;
    std::unordered_map<st::workspace::WindowId, Lock> m_windowLocks;
    Lock m_allLock;
    std::unique_ptr<LockService> m_locks;
    struct Origin {
        std::optional<st::ssh::SshSessionConfig> ssh;  // unsaved Quick Connect (no secrets)
        std::optional<st::conn::TelnetConfig> telnet;
        std::optional<st::conn::RawTcpConfig> raw;
        std::optional<st::conn::SerialConfig> serial;
        QString workingDirectory;                       // local shell started with an explicit directory
    };

    std::optional<st::workspace::PaneId> place(st::workspace::Pane seed, Placement placement, Origin origin);
    void createTerminalFor(st::workspace::PaneId pane);
    void destroyTerminal(st::workspace::PaneId pane);
    void launch(st::workspace::PaneId pane);
    void launchNow(st::workspace::PaneId pane);
    std::optional<st::workspace::PaneId> openUnsaved(std::string title, Origin origin, Placement placement);
    /// Through the pane's send queue. `answersPrompt`: the user pasted into this very pane.
    [[nodiscard]] st::sessions::AntiIdle antiIdle(st::workspace::PaneId pane) const;
    void pasteInto(st::workspace::PaneId pane, const QString& text, bool answersPrompt);
    CleartextSecretConfirmation m_confirmCleartextSecret;
    TerminalTransferDialogs m_transferDialogs;
    bool m_transferAutoDetect = true;
    std::function<std::unique_ptr<st::conn::SerialPort>()> m_serialPorts;
    void startPhase10(ActiveTerminal& term, const std::optional<st::conn::TelnetConfig>& telnet,
                      const std::optional<st::conn::RawTcpConfig>& raw, const std::optional<st::conn::SerialConfig>& serial);
    bool launchLocalPane(st::workspace::PaneId pane, ActiveTerminal& term, const QString& spec);
    void pumpQueue();
    void scheduleRestoreTick();
    [[nodiscard]] int connectingCount() const;
    void onStatusChanged(st::workspace::PaneId pane, st::workspace::PaneStatus status);
    void onTitleChanged(st::workspace::PaneId pane, const QString& title);
    void onConnectionEnded(st::workspace::PaneId pane, const st::ssh::ConnectionEnd& end, const QString& reason);
    void reconnectInPlace(st::workspace::PaneId pane);
    void startLogonActions(st::workspace::PaneId pane);
    /// The unencrypted-connection question before a saved secret is sent (logon actions and macro credential steps).
    GateAnswer confirmCleartextSecret(st::workspace::PaneId pane, const QString& session, const QString& connection);
    /// The attempt that needs an answer ends without one; retryHeld() makes it again once nothing covers the pane any more.
    void holdQuestion(st::workspace::PaneId pane);
    void retryHeld(st::workspace::PaneId pane);
    std::unordered_set<st::workspace::PaneId> m_heldPanes;
    [[nodiscard]] std::optional<st::ssh::ReconnectSettings> reconnectSettingsFor(st::workspace::PaneId pane) const;
    void afterTabClosed(st::workspace::TabId tab, bool remember);
    void rememberClosedTab(st::workspace::TabId tab);
    void instantiate(const st::workspace::Workspace::Imported& imported, bool launchPanes);
    [[nodiscard]] std::optional<st::shell::ShellInfo> resolveShell(const QString& spec) const;
    [[nodiscard]] std::shared_ptr<st::security::HostKeyStore> hostKeys();
    void markDirty();

    st::workspace::Workspace m_ws;
    std::unordered_map<st::workspace::PaneId, std::unique_ptr<ActiveTerminal>> m_terminals;
    std::unordered_map<st::workspace::PaneId, QPointer<Scratchpad>> m_pads;
    void createScratchpad(st::workspace::PaneId pane);
    struct Activity {
        quint64 bytes = 0;        // received when last looked
        std::int64_t since = -1;  // time of the last change (or of the connection); -1: not connected
        PaneMarks marks;
    };
    std::unordered_map<st::workspace::PaneId, Activity> m_activity;
    std::unordered_map<st::workspace::PaneId, st::sessions::TabColor> m_colors;
    std::unordered_set<st::workspace::WindowId> m_hiddenWindows;
    int m_idleMinutes = 10;
    bool m_rememberRecent = true;
    std::unordered_map<st::workspace::PaneId, std::int64_t> m_connectingSince;
    QTimer m_slotTimer;
    void recordRecent(st::workspace::PaneId pane);
    std::optional<st::workspace::PaneId> openSavedLater(const st::sessions::SavedSession& session);
    std::optional<QPoint> m_nextWindowPosition;
    QTimer m_marksTimer;
    WindowStateSource m_windowState;
    std::function<TerminalTransferDialogs(st::workspace::PaneId)> m_transferDialogsFactory;
    int m_sessionObserver = 0;
    struct PaneInfo {
        QString name;    // of the saved session
        QString target;
        std::int64_t connectedAt = -1;
        std::int64_t endedAt = -1;
    };
    std::unordered_map<st::workspace::PaneId, PaneInfo> m_paneInfo;
    void refreshColors();
    void afterMove(st::workspace::WindowId from);
    void emitActive(st::workspace::WindowId window);
    [[nodiscard]] bool isViewed(st::workspace::PaneId pane) const;
    void markSeen(st::workspace::TabId tab);
    /// Before another tab or window comes to the front: what the visible panes showed until now has been seen.
    void syncViewed();
    [[nodiscard]] std::vector<st::workspace::PaneId> broadcastTargets(st::workspace::PaneId source) const;
    [[nodiscard]] QWidget* dialogParentFor(st::workspace::PaneId pane) const { return m_dialogParent ? m_dialogParent(pane) : nullptr; }
    std::unordered_map<st::workspace::PaneId, Origin> m_origins;
    std::deque<st::workspace::PaneId> m_queue;          // SSH launches waiting for a slot
    std::deque<st::workspace::PaneId> m_restoreQueue;   // panes waiting to be started after a restore
    std::deque<st::workspace::TabSnapshot> m_closedTabs;
    std::unordered_map<st::workspace::PaneId, std::unique_ptr<ReconnectScheduler>> m_reconnect;
    std::optional<std::uint64_t> m_reconnectSeed;
    std::unordered_map<st::workspace::PaneId, std::unique_ptr<LogonRunner>> m_logon;
    std::unordered_map<st::workspace::PaneId, std::unique_ptr<MacroRunner>> m_macros;
    std::unique_ptr<MacroRecorder> m_recorder;
    std::optional<st::workspace::PaneId> m_recordingPane;
    std::optional<RecordedMacro> m_lockedRecording;  // in memory only
    st::workspace::PaneId m_lockedRecordingPane{};
    st::ssh::ReconnectSettings m_reconnectTiming;

    st::sessions::SessionManager* m_manager = nullptr;
    std::vector<st::shell::ShellInfo> m_shells;
    QString m_dataDir;
    std::function<QWidget*(st::workspace::PaneId)> m_dialogParent;
    std::shared_ptr<st::security::HostKeyStore> m_hostKeys;
    LaunchPolicy m_policy;
    st::workspace::SplitDirection m_newPaneDirection = st::workspace::SplitDirection::Vertical;
    QTimer m_saveTimer;
    QTimer m_restoreTimer;
    bool m_shuttingDown = false;
    BroadcastMode m_broadcastMode = BroadcastMode::Disabled;
    std::unordered_set<st::workspace::PaneId> m_broadcastPanes;
    bool m_pumping = false;
};

}  // namespace st::ui
