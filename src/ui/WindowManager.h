#pragma once

#include <QObject>
#include <QPointer>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "sftp/SftpTypes.h"
#include "ui/OptionsDialog.h"
#include "workspace/WorkspaceModel.h"

class QWidget;

namespace st::app {
class Settings;
}
namespace st::sessions {
class SessionManager;
}
namespace st::sftp {
class SftpTransferModel;
}

namespace st::ui {

class ForwardingController;
class MainWindow;
class SftpController;
class TrayController;
class CommandHistory;
class WorkspaceController;

/// What exists once for the application, however many windows are open (docs/workspace/windows.md): the workspace
/// controller with every terminal, the SFTP and forwarding controllers, the list of terminal transfers, and the list of
/// main windows. The first MainWindow creates and owns it; the others are created and deleted here. GUI thread only.
class WindowManager final : public QObject {
    Q_OBJECT
public:
    WindowManager(app::Settings& settings, MainWindow* first);
    ~WindowManager() override;

    [[nodiscard]] app::Settings& settings() noexcept { return m_settings; }
    /// The icon in the notification area (inactive unless an option asks for it).
    [[nodiscard]] TrayController& tray() noexcept { return *m_tray; }
    /// Recently used connections: deletes the stored targets and forgets earlier uses of saved sessions for the list.
    void clearRecent();
    [[nodiscard]] WorkspaceController& controller() noexcept { return *m_controller; }
    [[nodiscard]] st::sessions::SessionManager* sessionManager() const noexcept { return m_manager; }
    void setSessionManager(st::sessions::SessionManager* manager);
#ifdef ST_HAVE_SSH
    [[nodiscard]] SftpController& sftp() noexcept { return *m_sftp; }
    [[nodiscard]] ForwardingController& forwarding() noexcept { return *m_forwarding; }
    /// Terminal file transfers (X/Y/ZMODEM) of every pane in every window.
    [[nodiscard]] st::sftp::SftpTransferModel* transferModel() const noexcept { return m_transfers; }
    void cancelTransfer(std::uint64_t transferId);
#endif

    /// The open windows, in the order they were opened.
    [[nodiscard]] std::vector<MainWindow*> windows() const;
    [[nodiscard]] MainWindow* window(st::workspace::WindowId id) const;
    [[nodiscard]] MainWindow* windowOfPane(st::workspace::PaneId pane) const;
    /// The window the user works in (the last one that was active); never null while a window is open.
    [[nodiscard]] MainWindow* activeWindow() const;
    /// An empty window next to the active one.
    MainWindow* newWindow();

    /// Stores and applies values from the Options dialog in every window (nothing needs a restart).
    void applyOptions(const OptionsDialog::Values& values);
    /// Applies a theme name ("system", "light", "dark") to the application.
    static void applyTheme(const QString& theme);

    /// Ends the application with all its windows: asks about edited remote files first, stores the workspace with every
    /// window, then closes them. False when the question is still open (it calls quit() again) or was cancelled.
    bool quit();
    [[nodiscard]] bool quitting() const noexcept { return m_quitting; }
    /// Windows is ending the session: the next window that closes takes all of them with it.
    [[nodiscard]] bool sessionEnding() const noexcept { return m_sessionEnding; }

    /// What the command windows have sent, for all of them.
    [[nodiscard]] CommandHistory& commandHistory() const noexcept { return *m_history; }
    /// Where it is stored follows the option and the data folder.
    void applyCommandHistoryOption();

    /// The broadcast warning is shown once per run, not once per window.
    bool broadcastConfirmed = false;

signals:
    void windowsChanged();
    void optionsApplied();

private:
    void onWindowOpened(st::workspace::WindowId id);
    void onWindowClosed(st::workspace::WindowId id);

    app::Settings& m_settings;
    st::sessions::SessionManager* m_manager = nullptr;
    WorkspaceController* m_controller = nullptr;
    TrayController* m_tray = nullptr;
    CommandHistory* m_history = nullptr;
#ifdef ST_HAVE_SSH
    SftpController* m_sftp = nullptr;
    ForwardingController* m_forwarding = nullptr;
    st::sftp::SftpTransferModel* m_transfers = nullptr;
    std::unordered_map<std::uint64_t, st::workspace::PaneId> m_transferPanes;  // transfer id -> pane
#endif
    MainWindow* m_first = nullptr;  // owns this object
    std::vector<QPointer<MainWindow>> m_windows;
    std::vector<QPointer<MainWindow>> m_closed;  // released, deleted by the event loop - or with this object, if that is first
    bool m_quitting = false;
    bool m_sessionEnding = false;
    QStringList m_recoveryFiles;  // written when Windows asked; removed when the session goes on after all
    void dropRecovery();
    class SessionFilter;
    std::unique_ptr<SessionFilter> m_sessionFilter;
    bool m_editsDecided = false;  // the question about edited remote files allowed the end
};

}  // namespace st::ui
