#pragma once

#include <QByteArray>
#include <QString>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "conn/StreamDevice.h"
#include "terminal/TerminalTransport.h"

namespace st::conn {

/// TerminalTransport over a StreamDevice (TCP socket or serial port) with a StreamCodec (Telnet, raw mapping).
///
/// Threading: every public function is a GUI-thread call and returns at once. One worker thread per connection opens
/// the device and runs the I/O loop; it owns the device and the codec. Received data is staged under a mutex and
/// handed to the GUI thread with one queued call per burst, exactly like the SSH and local-shell transports: above
/// kStagingHighWater, or while the session asks for a pause, the worker stops reading, so a fast peer is throttled by
/// TCP flow control (or the serial driver's buffer and flow control) instead of filling memory.
///
/// Shutdown is bounded: close() requests a stop and interrupts the device; every blocking step of the worker (connect,
/// wait, serial I/O) returns within a few hundred milliseconds of the request. The destructor joins the worker.
///
/// End of a connection: connectionFailed() for errors (classified ConnErrorKind), ended() otherwise. The peer closing
/// the stream within kUserCloseWindow of the user's own input (exit, logout, Ctrl+D) counts as a normal end; a close at
/// any other moment counts as unexpected (the reconnect policy may retry it).
class StreamTransport : public st::terminal::TerminalTransport {
    Q_OBJECT
public:
    static constexpr std::size_t kStagingHighWater = 1024 * 1024;
    static constexpr std::size_t kInputLimit = 4 * 1024 * 1024;  // typed/pasted bytes not yet sent
    /// The worker takes no more than this at once, so that the rest can still be discarded (at 9600 baud, 4 KB are four seconds).
    static constexpr std::size_t kTextSlice = 4 * 1024;
    static constexpr std::size_t kBinarySlice = 16 * 1024;
    static constexpr std::chrono::milliseconds kUserCloseWindow{2000};

    enum class EndKind { RemoteClosedAfterInput, RemoteClosed, LocalRequest };

    explicit StreamTransport(QObject* parent = nullptr);
    ~StreamTransport() override;

    void open() override;
    void close() override;
    void write(const QByteArray& data) override;
    void writeBinary(const QByteArray& data) override;
    [[nodiscard]] std::size_t pendingWrite() const override;
    std::size_t discardPendingWrite() override;
    std::size_t discardPendingInput() override;
    void resize(st::terminal::TerminalSize size) override;
    [[nodiscard]] st::terminal::TransportState state() const override { return m_state; }
    void setOutputPaused(bool paused) override;
    void setBinaryMode(bool on) override;

    [[nodiscard]] std::optional<ConnError> lastError() const { return m_lastError; }
    [[nodiscard]] std::uint64_t bytesReceived() const noexcept { return m_received.load(); }
    [[nodiscard]] std::uint64_t bytesSent() const noexcept { return m_sent.load(); }
    /// Blocks until the worker has finished (shutdown paths and tests).
    bool waitForStopped(int milliseconds);
    /// Human-readable target ("host:23", "COM3 9600 8N1").
    [[nodiscard]] virtual QString displayTarget() const = 0;
    /// Tests: the device takes no more than this many bytes a second, like a slow line (0: no limit).
    void setWriteLimitForTesting(int bytesPerSecond) { m_writeLimit = bytesPerSecond; }

signals:
    void connectionFailed(int errorKind, const QString& message);
    void ended(st::conn::StreamTransport::EndKind kind);
    void notice(const QString& message);

protected:
    [[nodiscard]] virtual std::unique_ptr<StreamDevice> createDevice() = 0;
    [[nodiscard]] virtual std::unique_ptr<StreamCodec> createCodec() = 0;
    /// Wakes the worker (subclasses queue out-of-band requests, e.g. serial DTR/RTS, that the device applies in service()).
    void wakeWorker();

private:
    struct Shared;
    void setTransportState(st::terminal::TransportState state);
    void deliver(quint64 generation);
    void finish(quint64 generation, std::optional<ConnError> error, EndKind kind);
    void runWorker(std::stop_token stop, quint64 generation, std::shared_ptr<Shared> shared);

    st::terminal::TransportState m_state = st::terminal::TransportState::Closed;
    std::optional<ConnError> m_lastError;
    quint64 m_generation = 0;
    std::shared_ptr<Shared> m_shared;
    std::jthread m_worker;
    std::mutex m_controlMutex;
    StreamDevice* m_device = nullptr;  // guarded by m_controlMutex
    bool m_closeRequested = false;
    bool m_paused = false;
    bool m_binaryMode = false;
    st::terminal::TerminalSize m_size{80, 24};
    std::atomic<std::uint64_t> m_received{0};
    std::atomic<std::uint64_t> m_sent{0};
    std::atomic<int> m_writeLimit{0};
};

}  // namespace st::conn

Q_DECLARE_METATYPE(st::conn::StreamTransport::EndKind)
