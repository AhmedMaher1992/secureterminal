#pragma once

#include <QByteArray>
#include <QString>
#include <QTimer>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "shell/LocalShellConfig.h"
#include "terminal/TerminalTransport.h"

namespace st::platform::win {
class ConPtySession;
}

namespace st::shell {

// TerminalTransport that runs a local shell in a Windows pseudoconsole.
//
// All public methods are called from the GUI thread and never block. A
// ConPtySession I/O thread reads the pseudoconsole; its output is coalesced in
// a bounded staging buffer and handed to the GUI thread in a single queued call
// per burst (never one per read or per line). If the staging buffer fills, or
// the terminal session reports a large parse backlog via setOutputPaused(), the
// I/O thread stops reading, which makes a fast child block on a full pipe.
//
// States map onto TransportState: Closed (created/stopped), Connecting
// (starting the process), Open (running), Closing (stopping), Failed.
class LocalShellTransport : public st::terminal::TerminalTransport {
    Q_OBJECT
public:
    static constexpr std::size_t kStagingHighWater = 1024 * 1024;

    explicit LocalShellTransport(LocalShellConfig config, QObject* parent = nullptr);
    ~LocalShellTransport() override;

    void open() override;
    // Graceful stop: closes the pseudoconsole, force-kills the process tree after a grace period.
    void close() override;
    void write(const QByteArray& data) override;
    [[nodiscard]] std::size_t pendingWrite() const override;
    std::size_t discardPendingInput() override;
    void resize(st::terminal::TerminalSize size) override;
    [[nodiscard]] st::terminal::TransportState state() const override { return m_state; }
    void setOutputPaused(bool paused) override;

    // Immediate termination of the shell and everything it started.
    void kill();

    [[nodiscard]] quint32 processId() const noexcept { return m_pid; }
    [[nodiscard]] std::optional<quint32> exitCode() const noexcept { return m_exitCode; }
    [[nodiscard]] QString lastError() const { return m_lastError; }
    // Number of ResizePseudoConsole calls issued (resize requests are coalesced).
    [[nodiscard]] int resizeCallCount() const noexcept { return m_resizeCalls; }
    // True when the pseudoconsole runs in passthrough mode (valid once running).
    [[nodiscard]] bool passthroughActive() const noexcept;
    [[nodiscard]] const LocalShellConfig& config() const noexcept { return m_config; }
    // Blocks until the session has fully wound down; for shutdown paths and tests.
    bool waitForStopped(int milliseconds);

signals:
    void started(quint32 processId);
    void exited(quint32 exitCode);
    void warning(const QString& message);

private:
    void setState(st::terminal::TransportState state);
    void fail(const QString& message);
    void onOutputFromIoThread(const char* data, std::size_t size);
    void drain();
    void applyResize();

    LocalShellConfig m_config;
    std::unique_ptr<st::platform::win::ConPtySession> m_session;
    st::platform::win::ConPtySession* m_sessionPtr = nullptr;  // valid until destruction; used by the I/O thread

    st::terminal::TransportState m_state = st::terminal::TransportState::Closed;
    quint32 m_pid = 0;
    std::optional<quint32> m_exitCode;
    QString m_lastError;
    bool m_inputOverflowReported = false;

    // Shared with the I/O thread.
    std::mutex m_stageMutex;
    std::string m_staging;
    bool m_drainPosted = false;
    bool m_readPausedByStaging = false;

    // GUI thread only.
    bool m_sessionPaused = false;
    bool m_exitPending = false;
    quint32 m_pendingExitCode = 0;

    st::terminal::TerminalSize m_size;
    bool m_resizeDirty = false;
    int m_resizeCalls = 0;
    QTimer m_resizeTimer;
};

}  // namespace st::shell
