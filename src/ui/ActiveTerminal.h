#pragma once

#include "terminal/SecretPrompt.h"
#include "ui/SendQueue.h"
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>
#include <functional>
#include <memory>

#include "security/SecureString.h"
#include "shell/LocalShellConfig.h"
#include "sessions/Model.h"
#include "ssh/Reconnect.h"
#include "ssh/SshConfig.h"
#include "ui/DialogParent.h"
#include "ui/terminal/TerminalPalette.h"
#include "ui/terminal/TerminalView.h"
#include "workspace/WorkspaceModel.h"

class QWidget;

namespace st::terminal {
class TerminalSession;
class TerminalTransport;
}  // namespace st::terminal
namespace st::security {
class HostKeyStore;
}
namespace st::shell {
class LocalShellTransport;
}
namespace st::ssh {
class SshTransport;
}
namespace st::conn {
class StreamTransport;
}

namespace st::ui {

class OutputCapture;

class TerminalView;
class TerminalTransfer;

/// One running terminal: it owns the TerminalSession (engine), the transport and the TerminalView and nothing else.
/// It knows nothing about tabs, splits or saved sessions; the workspace controller owns it through a pane id.
/// Its connection status is derived from the transport's own state machine (TransportState / SshState).
///
/// The colours a profile selects (built-in scheme or its custom palette).
[[nodiscard]] TerminalPalette paletteFor(const st::sessions::TerminalProfile& profile);

/// Destruction is the only teardown path: requestShutdown() is the non-blocking "begin stopping" step (kill shell /
/// ask the SSH worker to disconnect) and the destructor then releases view, transport and session in that order.
class ActiveTerminal : public QObject {
    Q_OBJECT
public:
    ActiveTerminal(st::workspace::PaneId pane, const st::sessions::TerminalProfile& profile, QObject* parent = nullptr);
    ~ActiveTerminal() override;

    [[nodiscard]] st::workspace::PaneId paneId() const noexcept { return m_pane; }
    [[nodiscard]] TerminalView* view() const noexcept { return m_view; }
    [[nodiscard]] st::terminal::TerminalSession* session() const noexcept { return m_session.get(); }
    [[nodiscard]] st::terminal::TerminalTransport* transport() const noexcept { return m_transport.get(); }
    /// Everything that is sent here without being typed (docs/terminal/send-queue.md).
    [[nodiscard]] SendQueue* sendQueue() const noexcept { return m_send.get(); }
    /// The controller's part of the queue's rules: why nothing may be sent into this pane now (nullopt: it may).
    void setSendRefusal(std::function<std::optional<QString>()> refusal) { m_sendRefusal = std::move(refusal); }
    /// Whether the cursor line asks for a password or a code; stays true until the answer was sent (SecretInput).
    /// For input that goes to the pane next.
    [[nodiscard]] bool atSecretPrompt();
    /// The same question without consequences, for what looks again and again (the send queue). Asking must not count as the
    /// beginning of an answer: right after an answer was sent the prompt is still on the line of the cursor.
    [[nodiscard]] bool showsSecretPrompt() const;
    /// "Receive into File" (docs/terminal/text-files.md): what the remote side shows goes into a file until it is stopped.
    void startCapture(const QString& path, bool plain);
    void stopCapture(const QString& why = {});
    [[nodiscard]] bool capturing() const noexcept { return m_capture != nullptr; }
    /// For the bar: how much was written, or how it ended until dismissCapture(); empty: nothing to show.
    [[nodiscard]] QString captureText() const;
    void dismissCapture();
    /// What is sent when nothing was sent for a while (docs/terminal/anti-idle.md). `held`: a macro or logon actions run.
    void setAntiIdle(const st::sessions::AntiIdle& settings, std::function<bool()> held);
    /// Keys of the user: in the middle of a line that is being sent they wait for its end.
    void sendTyped(const QByteArray& bytes);
    /// File transfers (X/Y/ZMODEM) over the current connection.
    [[nodiscard]] TerminalTransfer* transfer() const noexcept { return m_transfer.get(); }
    [[nodiscard]] st::workspace::PaneStatus status() const noexcept { return m_status; }
    [[nodiscard]] const QString& title() const noexcept { return m_title; }
    [[nodiscard]] bool hasStarted() const noexcept { return m_transport != nullptr; }
    /// Last human-readable reason for a failure / end of session (never contains secrets).
    [[nodiscard]] const QString& lastMessage() const noexcept { return m_lastMessage; }
    [[nodiscard]] bool agentForwardingActive() const noexcept { return m_agentForwarding; }
    /// The current connection crosses the network in clear text (Telnet, raw TCP).
    [[nodiscard]] bool unencrypted() const noexcept { return m_unencrypted; }
    /// The secret-prompt guard of this pane (broadcast input and the macro recorder; see terminal/SecretPrompt.h).
    [[nodiscard]] st::terminal::SecretInput& secretInput() noexcept { return m_secretInput; }
    [[nodiscard]] st::conn::StreamTransport* streamTransport() const noexcept;
    [[nodiscard]] quint64 agentRequests() const noexcept { return m_agentRequests; }

    void startLocal(const st::shell::LocalShellConfig& config);
    /// Starts an SSH connection. Calling it again after the previous connection ended replaces the transport and keeps
    /// the terminal (screen and scrollback): this is how an automatic reconnect continues in the same pane.
    void startSsh(const st::ssh::SshSessionConfig& config, std::shared_ptr<st::security::HostKeyStore> hostKeys,
                  st::security::SecureString password, st::security::SecureString passphrase, DialogParent dialogParent,
                  std::vector<std::pair<st::security::SecureString, st::security::SecureString>> hopSecrets = {});
    /// Starts a Telnet, raw TCP or serial connection (Phase 10). Like startSsh, calling it again after the previous
    /// connection ended keeps the screen and scrollback. `unencrypted` marks the pane for the permanent indicator.
    void startConnection(std::unique_ptr<st::conn::StreamTransport> transport, const QString& logHost, bool unencrypted);
    void startLoopback();
    /// Marks the pane as waiting for a connection slot (the view shows a note).
    void markQueued();
    /// Shows a terminal-side failure without a transport (e.g. the saved session no longer exists).
    void fail(const QString& message);

    /// Non-blocking: begin stopping the transport. Safe to call repeatedly and before destruction.
    void requestShutdown();

    /// Writes an application message into the terminal (not sent to the remote side).
    void note(const QString& text, int sgrColor);

    [[nodiscard]] const st::sessions::TerminalProfile& profile() const noexcept { return m_profile; }
    /// Name used for %S in automatic log file names (the saved session's name; else the pane title).
    void setLogSessionName(const QString& name) { m_logSessionName = name; }
    /// The host used for %H (set by startSsh / startLocal).
    [[nodiscard]] const QString& logHost() const noexcept { return m_logHost; }

signals:
    void statusChanged(st::workspace::PaneStatus status);
    void titleChanged(const QString& title);  // from the terminal (OSC 0/2), only when it really changed
    void focused();                            // the view received keyboard focus
    void captureChanged();
    void cleanExit();                          // a local shell exited with code 0
    void loggingStarted(const QString& path);  // the profile's automatic logging started
    void loggingFailed(const QString& message);
    /// A connection ended (failed, ended remotely, or was closed here): SSH, Telnet, raw TCP, serial. Never emitted for
    /// local shells.
    void connectionEnded(const st::ssh::ConnectionEnd& end, const QString& reason);
    /// The current connection crosses the network unencrypted (Telnet, raw TCP), with a short description of it.
    void securityChanged(bool unencrypted, const QString& description);
    /// The connection needs an answer (host key, password, code), but a lock covers the pane: nothing was asked or answered.
    void questionHeld();
    /// Agent forwarding state of the current connection (inactive again when it ends).
    void agentForwardingChanged(bool active, int channels, quint64 requests);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void setStatus(st::workspace::PaneStatus status);
    void startAutomaticLogging();
    void attach(std::unique_ptr<st::terminal::TerminalTransport> transport, bool transfers = false, bool escapeControl = false);

    st::workspace::PaneId m_pane;
    std::unique_ptr<st::terminal::TerminalSession> m_session;
    std::unique_ptr<TerminalTransfer> m_transfer;  // X/Y/ZMODEM over this terminal's connection
    std::unique_ptr<SendQueue> m_send;
    OutputCapture* m_capture = nullptr;  // owned by the application: it finishes its file even when the pane is gone
    QString m_captureNotice;
    QTimer m_captureTick;
    QTimer m_idle;
    QByteArray m_idleText;
    std::function<bool()> m_idleHeld;
    void sendAgainstIdle();
    std::function<std::optional<QString>()> m_sendRefusal;
    std::unique_ptr<st::terminal::TerminalTransport> m_transport;
    QPointer<TerminalView> m_view;  // normally parented to the workspace view; deleted by us first
    QPointer<st::shell::LocalShellTransport> m_local;
#ifdef ST_HAVE_SSH
    QPointer<st::ssh::SshTransport> m_ssh;
#endif
    QPointer<st::conn::StreamTransport> m_stream;
    bool m_unencrypted = false;
    st::terminal::SecretInput m_secretInput;
    QString m_securityNote;
    void setSecurity(bool unencrypted, const QString& description);
    [[nodiscard]] bool cursorLineAsks() const;

public:
    [[nodiscard]] const QString& securityNote() const noexcept { return m_securityNote; }

private:
    st::workspace::PaneStatus m_status = st::workspace::PaneStatus::Idle;
    QString m_title;
    QString m_lastMessage;
    bool m_ended = false;
    bool m_failed = false;
    bool m_shutdownRequested = false;
    bool m_agentForwarding = false;
    quint64 m_agentRequests = 0;  // requestShutdown() was called for the current connection
    st::sessions::TerminalProfile m_profile;
    QString m_logSessionName;
    QString m_logHost;
    bool m_autoLogDone = false;  // once per connection
};

}  // namespace st::ui
