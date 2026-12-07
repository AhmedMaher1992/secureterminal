#pragma once

#include <QByteArray>
#include <QList>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "security/HostKeyStore.h"
#include "security/SecureString.h"
#include "ssh/SshConfig.h"
#include "ssh/SshInteraction.h"
#include "ssh/QtInteraction.h"
#include "ssh/SshSession.h"
#include "terminal/TerminalTransport.h"

namespace st::ssh {

/// TerminalTransport that runs an interactive SSH shell. The terminal engine sees only a
/// byte stream: nothing in here decodes, parses or interprets terminal data.
///
/// All public methods are called on the GUI thread and never block. An SshSession worker
/// thread does the DNS lookup, TCP connect, handshake, host-key check, authentication and
/// channel I/O; its output is coalesced in a bounded staging buffer (same scheme as the
/// local shell transport: above kStagingHighWater the worker stops reading the channel, so
/// the remote side is throttled by the SSH window) and delivered with one queued call per burst.
///
/// Decisions that need the user (unknown/changed host key, password, passphrase,
/// keyboard-interactive answers) are raised as signals on the GUI thread; the worker waits
/// for the matching answer*() call or for disconnect.
///
/// Lifecycle: open() starts a connection attempt, close() disconnects, and open() may be
/// called again once the transport is Closed or Failed (a fresh SshSession is created from
/// the same configuration; this is the hook for later reconnect/backoff logic).
class SshTransport : public st::terminal::TerminalTransport {
    Q_OBJECT
public:
    static constexpr std::size_t kStagingHighWater = 1024 * 1024;

    SshTransport(SshSessionConfig config, std::shared_ptr<st::security::HostKeyStore> hostKeys, QObject* parent = nullptr);
    ~SshTransport() override;

    // Optional secrets for the first authentication attempt; later attempts prompt.
    void setCredentials(st::security::SecureString password, st::security::SecureString keyPassphrase);
    // Per-hop secrets for a jump chain (0-based hop index); each is used once.
    void setHopCredentials(std::size_t hopIndex, st::security::SecureString password, st::security::SecureString keyPassphrase);

    void open() override;
    void close() override;
    void write(const QByteArray& data) override;
    void resize(st::terminal::TerminalSize size) override;
    [[nodiscard]] st::terminal::TransportState state() const override { return m_state; }
    void setOutputPaused(bool paused) override;
    [[nodiscard]] std::size_t pendingWrite() const override;
    std::size_t discardPendingWrite() override;

    [[nodiscard]] SshState sshState() const noexcept { return m_sshState; }
    [[nodiscard]] const SshSessionConfig& config() const noexcept { return m_config; }
    [[nodiscard]] std::optional<SshError> lastError() const { return m_lastError; }
    // Remote exit status when the shell ended normally and the server reported it.
    [[nodiscard]] std::optional<int> exitStatus() const noexcept { return m_exitStatus; }
    [[nodiscard]] int resizeCallCount() const noexcept { return m_resizeCalls; }
    [[nodiscard]] std::uint64_t bytesReceived() const noexcept;
    // Blocks until the worker has finished (for shutdown paths and tests).
    bool waitForStopped(int milliseconds);

    // Answers to the requests below. Thread-safe; ids come from the request signals.
    void answerHostKey(quint64 id, st::ssh::HostKeyDecision decision);
    void answerSecret(quint64 id, std::optional<st::security::SecureString> secret);
    void answerKeyboardInteractive(quint64 id, std::optional<std::vector<st::security::SecureString>> answers);

signals:
    void sshStateChanged(st::ssh::SshState state);
    // Terminal failure with the classified error (also reported through errorOccurred()).
    void connectionFailed(int errorKind, const QString& message);
    // The session ended without an error: remote exit (exitStatus >= 0 when known) or local disconnect.
    void disconnected(int exitStatus);
    void notice(const QString& message);
    /// Agent forwarding of this connection: accepted by the server, forwarded channels open, requests seen.
    void agentForwardingChanged(bool active, int channels, quint64 requests);
    /// Environment variables the server did not accept (OpenSSH: not listed in AcceptEnv).
    void environmentRefused(const QStringList& names);

    void hostKeyDecisionRequested(quint64 id, const st::ssh::HostKeyPrompt& prompt);
    void passwordRequested(quint64 id, const QString& user, const QString& host, bool retry);
    void passphraseRequested(quint64 id, const QString& keyPath);
    void keyboardInteractiveRequested(quint64 id, const QString& name, const QString& instruction, const QStringList& prompts,
                                      const QList<bool>& echo);

private:
    void setTransportState(st::terminal::TransportState state);
    void handleState(quint64 generation, SshState state);
    void handleFinished(quint64 generation, const SshError& error, std::optional<int> exitStatus);
    void onOutputFromWorker(const char* data, std::size_t size);
    void drain();
    void applyResize();

    SshSessionConfig m_config;
    std::shared_ptr<st::security::HostKeyStore> m_hostKeys;
    std::shared_ptr<QtInteraction> m_interaction;
    std::unique_ptr<SshSession> m_session;
    quint64 m_generation = 0;

    st::terminal::TransportState m_state = st::terminal::TransportState::Closed;
    SshState m_sshState = SshState::Disconnected;
    std::optional<SshError> m_lastError;
    std::optional<int> m_exitStatus;
    bool m_closeRequested = false;
    bool m_inputOverflowReported = false;

    // Shared with the worker thread.
    std::mutex m_stageMutex;
    std::string m_staging;
    bool m_drainPosted = false;
    bool m_readPausedByStaging = false;

    // GUI thread only.
    bool m_sessionPaused = false;
    bool m_finishPending = false;
    SshError m_pendingError;
    std::optional<int> m_pendingExit;

    st::terminal::TerminalSize m_size{80, 24};
    bool m_resizeDirty = false;
    int m_resizeCalls = 0;
    QTimer m_resizeTimer;
};

}  // namespace st::ssh

Q_DECLARE_METATYPE(st::ssh::SshState)
