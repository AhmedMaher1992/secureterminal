#pragma once

#include <QObject>
#include <QString>
#include <QTimer>
#include <memory>
#include <optional>
#include <vector>

#include "security/HostKeyStore.h"
#include "security/SecureString.h"
#include "sftp/SftpService.h"
#include "ssh/QtInteraction.h"

namespace st::sftp {

/// GUI-thread face of one SFTP connection (an SftpService plus the interaction bridge for prompts).
///
/// Every public method is called on the GUI thread and never blocks. The service's worker thread reports through callbacks,
/// which this class turns into queued calls onto itself, so every signal below is emitted on the GUI thread (item models
/// and widgets can be updated directly from them). Reconnecting is a new SftpConnection built from the same configuration:
/// an instance is single-use, exactly like SshSession.
class SftpConnection : public QObject {
    Q_OBJECT
public:
    SftpConnection(st::ssh::SshSessionConfig config, std::shared_ptr<st::security::HostKeyStore> hostKeys,
                   SftpServiceOptions options = {}, QObject* parent = nullptr);
    ~SftpConnection() override;

    /// The bridge that raises host-key / password / passphrase / keyboard-interactive requests; connect an
    /// st::ui::SshPromptHandler to it (the same dialogs the terminal uses).
    [[nodiscard]] st::ssh::QtInteraction* interaction() noexcept { return m_interaction.get(); }
    /// Optional secrets for the first authentication attempt (from the credential store); consumed once, never kept.
    void setCredentials(st::security::SecureString password, st::security::SecureString passphrase);
    void setHopCredentials(std::size_t hopIndex, st::security::SecureString password, st::security::SecureString passphrase);

    void open();
    /// Graceful: cancels transfers (remote temporaries are removed), then disconnects; falls back to abort() after 3 s.
    void close();
    /// Immediate: stops the worker and shuts the socket down.
    void abort();

    [[nodiscard]] SftpState state() const noexcept { return m_state; }
    [[nodiscard]] const SftpError& lastError() const noexcept { return m_lastError; }
    [[nodiscard]] const st::ssh::SshSessionConfig& config() const noexcept { return m_config; }
    [[nodiscard]] bool isFinished() const noexcept { return m_finished; }
    [[nodiscard]] bool waitForStopped(int milliseconds);

    // ---- requests. 0 = not submitted (the reason is in `submitError`, also reported through operationRefused()).
    RequestId list(const SftpPath& path);
    RequestId stat(const SftpPath& path, bool followLinks = false);
    RequestId makeDirectory(const SftpPath& path);
    RequestId remove(const SftpPath& path, bool recursive);
    RequestId rename(const SftpPath& from, const SftpPath& to);
    RequestId setPermissions(const SftpPath& path, std::uint32_t mode);
    RequestId canonicalize(const QString& path);
    /// Appends a public key line to ~/.ssh/authorized_keys (see SftpService::installPublicKey).
    RequestId installPublicKey(const QString& publicKeyLine);
    void cancelRequest(RequestId id);

    TransferId upload(const QString& localPath, const SftpPath& remotePath, bool isDirectory, ConflictPolicy policy);
    TransferId download(const SftpPath& remotePath, const QString& localPath, bool isDirectory, ConflictPolicy policy);
    /// Any prepared request (used to resume an interrupted transfer).
    TransferId submit(const TransferRequest& request);
    void cancelTransfer(TransferId id);
    void cancelAllTransfers();
    void setMaxActiveTransfers(int n);

signals:
    void stateChanged(st::sftp::SftpState state);
    void sshStateChanged(st::ssh::SshState state);
    void notice(const QString& message);
    void directoryChunk(quint64 request, const st::sftp::SftpPath& path, const std::vector<st::sftp::SftpFileInfo>& entries, bool last,
                        const st::sftp::SftpError& error);
    void operationFinished(quint64 request, const st::sftp::SftpOperationResult& result);
    void operationRefused(const st::sftp::SftpError& error);
    void transferChanged(const st::sftp::TransferProgress& progress);
    /// Exactly once. Empty error = the user closed the connection.
    void finished(const st::sftp::SftpError& error);

private:
    template <class Fn>
    void post(Fn&& fn);
    RequestId unwrap(const std::variant<RequestId, SftpError>& r);

    st::ssh::SshSessionConfig m_config;
    std::shared_ptr<st::security::HostKeyStore> m_hostKeys;
    std::shared_ptr<st::ssh::QtInteraction> m_interaction;
    SftpServiceOptions m_options;
    std::unique_ptr<SftpService> m_service;
    QTimer m_closeTimer;
    SftpState m_state = SftpState::Created;
    SftpError m_lastError;
    bool m_finished = false;
    bool m_opened = false;
};

}  // namespace st::sftp

Q_DECLARE_METATYPE(st::sftp::SftpState)
Q_DECLARE_METATYPE(st::sftp::SftpPath)
Q_DECLARE_METATYPE(st::sftp::SftpError)
Q_DECLARE_METATYPE(st::sftp::SftpOperationResult)
Q_DECLARE_METATYPE(st::sftp::TransferProgress)
Q_DECLARE_METATYPE(std::vector<st::sftp::SftpFileInfo>)
