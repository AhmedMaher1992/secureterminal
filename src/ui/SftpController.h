#pragma once

#include <QObject>
#include <QPointer>
#include <QString>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "security/HostKeyStore.h"
#include "ssh/Reconnect.h"
#include "ui/DialogParent.h"
#include "ssh/SshConfig.h"
#include "ui/UnsavedEdits.h"

class QWidget;

namespace st::sessions {
class SessionManager;
}
namespace st::sftp {
class SftpConnection;
struct SftpError;
}

namespace st::ui {

class SftpBrowser;
class ReconnectScheduler;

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
    void setDialogParent(DialogParent parent) { m_dialogParent = std::move(parent); }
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
    /// Automatic reconnect state of a browser opened from a saved session whose reconnect mode is not Off.
    [[nodiscard]] ReconnectScheduler* reconnectScheduler(Id id) const;
    void setReconnectSeed(std::optional<std::uint64_t> seed) noexcept { m_reconnectSeed = seed; }
    /// Timing (delays, factor, jitter) of reconnects; mode and attempt cap always come from the saved session.
    void setReconnectTiming(const st::ssh::ReconnectSettings& timing) noexcept { m_reconnectTiming = timing; }
    /// Immediate teardown of everything (application exit). Never blocks beyond joining workers that were told to stop.
    /// Edited files that were not uploaded are kept for the next start (RemoteEditManager), never deleted here.
    void shutdown();

    // ---- Phase 13: edited files that were not uploaded
    /// Asks what to do with them (default: askAboutUnsavedEdits, not modal for the application). The prompt calls its
    /// answer function once, now or later.
    using UnsavedEditsPrompt = std::function<void(const QList<UnsavedEdit>& files, const QString& problem, UnsavedEditsAnswerFn answer)>;
    void setUnsavedEditsPrompt(UnsavedEditsPrompt prompt) { m_unsavedPrompt = std::move(prompt); }
    [[nodiscard]] bool hasUnsavedEdits();
    /// Edited files that were not uploaded, in the browsers of one saved session (the Active Sessions panel).
    [[nodiscard]] int unsavedEditsOf(const std::string& savedSessionId);
    /// Closes one browser (its tab's close button): when edited files were not uploaded, asks first and acts on the
    /// answer (upload and close when done, save copies, discard, or keep it open).
    void requestClose(Id id);
    /// The same for every browser before the application closes: `proceed` runs once everything may close (at once
    /// when nothing is unsaved); never when the user cancels. One question at a time: false when one is still open.
    bool requestCloseAll(std::function<void()> proceed);
    [[nodiscard]] bool isAskingAboutUnsaved() const noexcept { return m_closePlan != nullptr; }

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
        std::unique_ptr<ReconnectScheduler> reconnect;
        bool listed = false;   // the current connection has shown a directory
        bool held = false;     // a lock kept its question back: connects again after unlocking
        QString resumePath;    // where the last working connection was; reconnects continue there
    };

    Active* find(Id id);
    const Active* find(Id id) const;
    /// Builds and opens the connection of `a` (re-reading the saved session and its secret); false when impossible.
    bool start(Active& a, QString& error);
    void retire(std::unique_ptr<st::sftp::SftpConnection> connection, bool graceful);
    void onConnectionFinished(Id id, const st::sftp::SftpConnection* connection, const st::sftp::SftpError& error);
    void autoReconnect(Id id);
    void holdQuestion(Id id);
    void retryHeld();
    struct ClosePlan {
        std::vector<Id> ids;
        std::function<void()> proceed;
        quint64 token = 0;
        bool uploading = false;
    };
    bool beginClose(std::vector<Id> ids, std::function<void()> proceed);
    QList<UnsavedEdit> unsavedFor(const std::vector<Id>& ids);
    void askAboutUnsaved(const QString& problem);
    void onUnsavedAnswer(quint64 token, const UnsavedEditsAnswer& answer);
    void checkCloseUploads();
    void finishClose();

    st::sessions::SessionManager* m_manager = nullptr;
    DialogParent m_dialogParent;
    std::function<std::shared_ptr<st::security::HostKeyStore>()> m_hostKeys;
    std::function<void(SftpBrowser&)> m_dialogsFactory;
    std::shared_ptr<st::security::HostKeyStore> m_ownedStore;
    std::vector<std::unique_ptr<Active>> m_active;
    std::vector<std::unique_ptr<st::sftp::SftpConnection>> m_closing;  // finishing their graceful close
    Id m_next = 0;
    std::optional<std::uint64_t> m_reconnectSeed;
    st::ssh::ReconnectSettings m_reconnectTiming;
    bool m_shuttingDown = false;
    UnsavedEditsPrompt m_unsavedPrompt;
    std::unique_ptr<ClosePlan> m_closePlan;
    quint64 m_closeToken = 0;
};

}  // namespace st::ui
