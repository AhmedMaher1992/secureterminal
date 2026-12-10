#pragma once
// Phase 12 part 2: one catalogue of every dialog, dock and bar of the application, shared by the screenshot gallery
// (st_gallery) and the automated dialog checks (test_dialog_checks). Each entry opens its window through the real
// application where it can: a MainWindow with a session database in a temporary SECURETERMINAL_HOME, its menu actions
// and session browser, and real connections to local test peers (an asyncssh server for SSH and SFTP, scripted TCP
// peers for Telnet and raw TCP). Modal dialogs are caught while their exec() runs, visited, then rejected.
#include <QPointer>
#include <QString>
#include <QTemporaryDir>
#include <functional>
#include <memory>
#include <vector>

class QWidget;
class QAction;

namespace st::app {
class Settings;
}
namespace st::sessions {
class SessionManager;
}
namespace st::ui {
class MainWindow;
}
namespace sshtest {
class PyServer;
}
namespace conntest {
class TcpPeer;
class MultiPeer;
}

namespace gallery {

/// Everything the entries share. Construct after QApplication; set SECURETERMINAL_HOME to `home()` before that.
class Env {
public:
    explicit Env(bool firstRun = false);
    ~Env();
    Env(const Env&) = delete;
    Env& operator=(const Env&) = delete;

    [[nodiscard]] st::ui::MainWindow& window() { return *m_window; }
    [[nodiscard]] st::sessions::SessionManager& manager() { return *m_manager; }
    /// Starts the asyncssh test server on first use (SFTP root with sample files, password and keyboard-interactive).
    [[nodiscard]] quint16 sshPort(QString* why = nullptr);
    [[nodiscard]] QString dir() const { return m_dir.path(); }
    [[nodiscard]] QString sessionId(const QString& name) const;
    /// A menu command by its path ("Tools > Options..."), as the user guide writes it.
    [[nodiscard]] QAction* menuAction(const QString& path) const;
    /// Ensures the main window shows the gallery workspace (raw TCP, Telnet and split panes with fixed content).
    void prepareWorkspace();

    static constexpr const char* kPassword = "gallery-Pw-7c41";

private:
    friend struct Peers;
    QTemporaryDir m_dir;
    std::unique_ptr<st::app::Settings> m_settings;
    std::unique_ptr<st::sessions::SessionManager> m_manager;
    std::unique_ptr<st::ui::MainWindow> m_window;
    std::unique_ptr<sshtest::PyServer> m_server;
    std::vector<std::unique_ptr<conntest::MultiPeer>> m_peers;
    bool m_workspaceReady = false;
    bool m_firstRun = false;
};

struct Entry {
    QString name;        // file name stem
    QString what;        // one line for the index
    bool dialog = true;  // a QDialog (checked by test_dialog_checks); false: a dock, bar or the main window
    bool needsServer = false;
    bool firstRun = false;  // needs its own Env(true): an empty database, as on a first start
    /// Makes the window appear. Either returns the widget to visit (non-modal), or runs a modal exec() during which the
    /// catcher visits the dialog, and returns nullptr.
    std::function<QWidget*(Env&)> open;
    /// Optional clean-up after a non-modal visit.
    std::function<void(Env&)> close;
};

[[nodiscard]] std::vector<Entry> entries();

/// Opens `entry`, waits until its window is shown and laid out, calls `visit(window)` once, then closes it. Returns
/// an empty string on success or what went wrong. `visit` may close the window itself (the Esc check does).
QString run(Env& env, const Entry& entry, const std::function<void(QWidget*)>& visit, int timeoutMs = 20000);

/// Processes events for `ms` milliseconds.
void settle(int ms);

}  // namespace gallery
