#pragma once

#include <QObject>
#include <QPointer>
#include <QString>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "security/HostKeyStore.h"
#include "ssh/SshConfig.h"

class QWidget;

namespace st::sessions {
class SessionManager;
}
namespace st::sftp {
class SftpConnection;
}

namespace st::ui {

class SftpBrowser;

/// Application service for SFTP browsers, the counterpart of WorkspaceController for terminals. It creates one
/// SftpConnection (its own SSH connection) and one SftpBrowser per "open SFTP", launches them from saved sessions through the
/// same SessionLauncher/credential path as terminals, and owns their lifetime. MainWindow only hosts the browser widgets.
///
/// SFTP does NOT touch the workspace model: an SFTP browser is not a terminal pane, so panes, tabs and persisted layouts are
/// unaffected, and closing a browser never touches a terminal (they are separate SSH connections by design).
/// GUI thread only; nothing here blocks.
class SftpController : public QObject {
    Q_OBJECT
public:
    using Id = std::uint64_t;  // runtime-only, increasing, never reused (like pane ids)

    explicit SftpController(QObject* parent = nullptr);
    ~SftpController() override;

    void setSessionManager(st::sessions::SessionManager* manager) noexcept { m_manager = manager; }
    void setDialogParent(QWidget* parent) noexcept { m_dialogParent = parent; }
    /// The host-key store shared with the terminals (so an SFTP browser never creates a second trust database).
    void setHostKeyProvider(std::function<std::shared_ptr<st::security::HostKeyStore>()> provider) { m_hostKeys = std::move(provider); }
    /// Replaces the dialogs of newly created browsers (tests).
    void setDialogsFactory(std::function<void(SftpBrowser&)> factory) { m_dialogsFactory = std::move(factory); }

    /// Opens an SFTP browser for a saved SSH session (credentials come from the credential store when saved there).
    std::optional<Id> openForSaved(const QString& sessionId);
    /// Opens one for an unsaved connection (Quick Connect); secrets are prompted for.
    std::optional<Id> openForConfig(const st::ssh::SshSessionConfig& config, const QString& title, const QString& startPath = {});

    /// Graceful close of one browser (its transfers are cancelled, remote temporaries removed; bounded).
    void close(Id id);
    /// Fresh connection for the same browser (manual reconnect).
    bool reconnect(Id id);
    /// Immediate teardown of everything (application exit). Never blocks beyond joining workers that were told to stop.
    void shutdown();

    [[nodiscard]] SftpBrowser* browser(Id id) const;
    [[nodiscard]] st::sftp::SftpConnection* connection(Id id) const;
    [[nodiscard]] std::vector<Id> ids() const;
    [[nodiscard]] int count() const noexcept { return static_cast<int>(m_active.size()); }
    [[nodiscard]] bool isShuttingDown() const noexcept { return m_shuttingDown; }

signals:
    void opened(st::ui::SftpController::Id id, st::ui::SftpBrowser* browser, const QString& title);
    void closed(st::ui::SftpController::Id id);
    void message(const QString& text);
    void errorOccurred(const QString& text);

private:
    struct Launch {
        std::optional<std::string> savedSessionId;
        st::ssh::SshSessionConfig config;  // unsaved sessions only; never contains secrets
        QString title;
        QString startPath;
    };
    struct Active {
        Id id = 0;
        Launch launch;
        std::unique_ptr<st::sftp::SftpConnection> connection;
        QPointer<SftpBrowser> browser;
    };

    Active* find(Id id);
    const Active* find(Id id) const;
    /// Builds and opens the connection of `a` (re-reading the saved session and its secret); false when impossible.
    bool start(Active& a, QString& error);
    void retire(std::unique_ptr<st::sftp::SftpConnection> connection, bool graceful);

    st::sessions::SessionManager* m_manager = nullptr;
    QWidget* m_dialogParent = nullptr;
    std::function<std::shared_ptr<st::security::HostKeyStore>()> m_hostKeys;
    std::function<void(SftpBrowser&)> m_dialogsFactory;
    std::shared_ptr<st::security::HostKeyStore> m_ownedStore;
    std::vector<std::unique_ptr<Active>> m_active;
    std::vector<std::unique_ptr<st::sftp::SftpConnection>> m_closing;  // finishing their graceful close
    Id m_next = 0;
    bool m_shuttingDown = false;
};

}  // namespace st::ui
