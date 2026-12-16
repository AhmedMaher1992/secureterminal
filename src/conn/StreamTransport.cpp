#include "conn/StreamTransport.h"

#include <QElapsedTimer>
#include <QMetaObject>
#include <QThread>
#include <vector>

#include "common/Logger.h"
#include "conn/LineMapping.h"
#include "security/SecureString.h"

namespace st::conn {

using st::terminal::TransportState;
using Clock = std::chrono::steady_clock;

namespace {
constexpr const char* kLog = "conn";
constexpr std::size_t kReadChunk = 64 * 1024;
constexpr int kReadsPerTurn = 4;  // bounded work per loop turn so input and resizes are never starved
}  // namespace

/// State shared by the GUI thread and one connection's worker. Everything is guarded by `mutex`.
namespace {

// Text that is taken from the front in pieces, without moving the rest every time. Wiped behind the reading position: typed
// input can be a password.
class Waiting {
public:
    void append(const char* data, std::size_t size) { m_text.append(data, size); }
    [[nodiscard]] std::size_t size() const noexcept { return m_text.size() - m_at; }
    void take(std::string& into, std::size_t most) {
        const std::size_t n = std::min(most, size());
        into.assign(m_text, m_at, n);
        st::security::secureZero(m_text.data() + m_at, n);
        m_at += n;
        if (m_at == m_text.size()) {
            m_text.clear();
            m_at = 0;
        } else if (m_at > 1024 * 1024) {
            m_text.erase(0, m_at);
            m_at = 0;
        }
    }
    std::size_t clear() {
        const std::size_t n = size();
        st::security::secureZero(m_text.data(), m_text.size());
        m_text.clear();
        m_at = 0;
        return n;
    }

private:
    std::string m_text;
    std::size_t m_at = 0;
};

}  // namespace

struct StreamTransport::Shared {
    std::mutex mutex;
    std::string staging;  // peer -> terminal, waiting for the GUI thread
    bool drainPosted = false;
    Waiting input;    // terminal -> peer, not yet given to the codec
    Waiting binary;   // file-transfer bytes, not yet given to the codec (no newline mapping)
    std::atomic<std::size_t> taken{0};  // what the worker holds and the device has not accepted yet
    bool inputOverflowReported = false;
    bool resizePending = false;
    int columns = 80;
    int rows = 24;
    bool paused = false;
    Clock::time_point lastInput{};
    std::atomic<bool> localEcho{false};
    std::atomic<bool> binaryMode{false};  // a file transfer runs: received bytes without line mapping
    std::atomic<bool> done{false};
};

StreamTransport::StreamTransport(QObject* parent) : TerminalTransport(parent) {
    static const int registered = [] {
        qRegisterMetaType<st::conn::StreamTransport::EndKind>();
        return 0;
    }();
    (void)registered;
}

StreamTransport::~StreamTransport() {
    if (m_worker.joinable()) {
        m_worker.request_stop();
        {
            std::lock_guard lock(m_controlMutex);
            if (m_device != nullptr) m_device->interrupt();
        }
        m_worker.join();
    }
}

void StreamTransport::setTransportState(TransportState state) {
    if (m_state == state) return;
    m_state = state;
    emit stateChanged(state);
}

void StreamTransport::open() {
    if (m_state == TransportState::Connecting || m_state == TransportState::Open || m_state == TransportState::Closing) return;
    if (m_worker.joinable()) m_worker.join();  // a finished connection: its worker has already returned
    m_closeRequested = false;
    m_lastError.reset();
    const quint64 generation = ++m_generation;
    auto shared = std::make_shared<Shared>();
    shared->columns = m_size.columns;
    shared->rows = m_size.rows;
    shared->paused = m_paused;
    shared->binaryMode = m_binaryMode;
    m_shared = shared;
    std::unique_ptr<StreamDevice> device = createDevice();
    std::unique_ptr<StreamCodec> codec = createCodec();
    setTransportState(TransportState::Connecting);
    m_worker = std::jthread([this, generation, shared, device = std::move(device), codec = std::move(codec)](std::stop_token stop) mutable {
        StreamDevice* raw = device.get();
        {
            std::lock_guard lock(m_controlMutex);
            m_device = raw;
        }
        std::optional<ConnError> error;
        EndKind kind = EndKind::LocalRequest;
        // ---------------------------------------------------------------- connect / open
        if (auto failure = device->open(stop)) {
            if (!stop.stop_requested()) error = std::move(failure);
        } else if (!stop.stop_requested()) {
            QMetaObject::invokeMethod(this, [this, generation] {
                if (generation == m_generation && m_state == TransportState::Connecting) setTransportState(TransportState::Open);
            }, Qt::QueuedConnection);
            // ------------------------------------------------------------ I/O loop
            std::string toPeer;
            std::string toTerminal;
            std::string input;
            std::string binary;
            Clock::time_point limitedSince{};  // setWriteLimitForTesting()
            std::uint64_t limited = 0;
            std::vector<char> buffer(kReadChunk);
            codec->opened(toPeer);
            shared->localEcho = codec->wantsLocalEcho();
            bool sizeSent = false;
            for (;;) {
                if (stop.stop_requested()) break;
                bool resize = false;
                int columns = 0, rows = 0;
                bool paused = false;
                std::size_t staged = 0;
                {
                    std::lock_guard lock(shared->mutex);
                    if (toPeer.size() < kTextSlice) shared->input.take(input, kTextSlice);  // only while the device keeps up
                    if (toPeer.size() < kBinarySlice) shared->binary.take(binary, kBinarySlice);
                    shared->taken = toPeer.size() + input.size() + binary.size();
                    resize = shared->resizePending || !sizeSent;
                    shared->resizePending = false;
                    columns = shared->columns;
                    rows = shared->rows;
                    paused = shared->paused;
                    staged = shared->staging.size();
                }
                if (resize) {
                    codec->resized(columns, rows, toPeer);
                    sizeSent = true;
                }
                if (!input.empty()) {
                    codec->fromTerminal(input, toPeer);
                    // Typed input can be a password (typed, or sent by a macro or logon step): wiped, not just cleared.
                    st::security::secureZero(input.data(), input.size());
                    input.clear();
                }
                if (!binary.empty()) {
                    codec->fromTerminalBinary(binary, toPeer);
                    binary.clear();
                }
                if (auto e = device->service()) {
                    error = std::move(e);
                    break;
                }
                const bool wantRead = !paused && staged < kStagingHighWater;
                std::size_t mayWrite = toPeer.size();
                if (const int limit = m_writeLimit; limit > 0) {
                    const auto now = Clock::now();
                    if (limitedSince == Clock::time_point{}) limitedSince = now;
                    const auto allowed = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now - limitedSince).count()) * static_cast<std::uint64_t>(limit) / 1000;
                    mayWrite = allowed > limited ? std::min<std::size_t>(mayWrite, static_cast<std::size_t>(allowed - limited)) : 0;
                }
                const StreamDevice::Events ev = device->wait(wantRead, mayWrite > 0, std::chrono::milliseconds(mayWrite < toPeer.size() ? 5 : 200));
                if (stop.stop_requested()) break;
                bool ended = false;
                if (wantRead && ev.readable) {
                    for (int i = 0; i < kReadsPerTurn && !ended; ++i) {
                        StreamDevice::Io io = StreamDevice::Io::Ok;
                        ConnError readError;
                        const std::size_t n = device->read(buffer.data(), buffer.size(), io, readError);
                        if (io == StreamDevice::Io::Closed) {
                            Clock::time_point last;
                            {
                                std::lock_guard lock(shared->mutex);
                                last = shared->lastInput;
                            }
                            kind = Clock::now() - last < kUserCloseWindow ? EndKind::RemoteClosedAfterInput : EndKind::RemoteClosed;
                            ended = true;
                            break;
                        }
                        if (io == StreamDevice::Io::Error) {
                            error = readError;
                            ended = true;
                            break;
                        }
                        if (n == 0) break;
                        m_received += n;
                        toTerminal.clear();
                        if (shared->binaryMode) codec->fromPeerBinary(std::string_view(buffer.data(), n), toTerminal, toPeer);
                        else codec->fromPeer(std::string_view(buffer.data(), n), toTerminal, toPeer);
                        shared->localEcho = codec->wantsLocalEcho();
                        if (!toTerminal.empty()) {
                            bool post = false;
                            {
                                std::lock_guard lock(shared->mutex);
                                shared->staging += toTerminal;
                                post = !shared->drainPosted;
                                shared->drainPosted = true;
                                if (shared->staging.size() >= kStagingHighWater) i = kReadsPerTurn;  // stop reading this turn
                            }
                            if (post) QMetaObject::invokeMethod(this, [this, generation] { deliver(generation); }, Qt::QueuedConnection);
                        }
                        if (n < buffer.size()) break;
                    }
                }
                if (ended) break;
                if (mayWrite > 0) {
                    StreamDevice::Io io = StreamDevice::Io::Ok;
                    ConnError writeError;
                    const std::size_t n = device->write(toPeer.data(), mayWrite, io, writeError);
                    if (io == StreamDevice::Io::Error || io == StreamDevice::Io::Closed) {
                        error = io == StreamDevice::Io::Error ? writeError
                                                              : ConnError{ConnErrorKind::ConnectionLost, "The connection was closed while sending", {}};
                        break;
                    }
                    m_sent += n;
                    limited += n;
                    st::security::secureZero(toPeer.data(), n);  // the sent part may hold a password
                    toPeer.erase(0, n);
                    shared->taken = toPeer.size();
                }
            }
        }
        {
            std::lock_guard lock(m_controlMutex);
            m_device = nullptr;
        }
        device->close();
        if (stop.stop_requested()) {
            error.reset();
            kind = EndKind::LocalRequest;
        }
        shared->done = true;
        QMetaObject::invokeMethod(this, [this, generation, error, kind] { finish(generation, error, kind); }, Qt::QueuedConnection);
    });
}

void StreamTransport::deliver(quint64 generation) {
    if (generation != m_generation || !m_shared) return;
    std::string data;
    {
        std::lock_guard lock(m_shared->mutex);
        data.swap(m_shared->staging);
        m_shared->drainPosted = false;
    }
    if (!data.empty()) emit dataReceived(QByteArray(data.data(), static_cast<qsizetype>(data.size())));
    wakeWorker();  // reading may have stopped at the high-water mark
}

void StreamTransport::finish(quint64 generation, std::optional<ConnError> error, EndKind kind) {
    if (generation != m_generation) return;
    deliver(generation);  // anything still staged comes first
    if (m_worker.joinable()) m_worker.join();  // already returned: this is its last message
    if (m_closeRequested) {
        error.reset();
        kind = EndKind::LocalRequest;
    }
    if (error) {
        ST_INFO(kLog, "connection to {} failed: {} ({})", displayTarget().toStdString(), st::ssh::toString(error->kind), error->detail);
        m_lastError = error;
        setTransportState(TransportState::Failed);
        emit errorOccurred(QString::fromStdString(error->message));
        emit connectionFailed(static_cast<int>(error->kind), QString::fromStdString(error->message));
        return;
    }
    setTransportState(TransportState::Closed);
    emit ended(kind);
}

void StreamTransport::close() {
    m_closeRequested = true;
    if (!m_worker.joinable() || m_shared == nullptr || m_shared->done) {
        if (m_state != TransportState::Failed) setTransportState(TransportState::Closed);
        return;
    }
    setTransportState(TransportState::Closing);
    m_worker.request_stop();
    std::lock_guard lock(m_controlMutex);
    if (m_device != nullptr) m_device->interrupt();
}

void StreamTransport::write(const QByteArray& data) {
    if (data.isEmpty() || m_state != TransportState::Open || !m_shared) return;
    if (m_shared->localEcho) {
        const std::string echo = LineMapping(LineOptions{true, NewlineMode::Cr, false}).echo(std::string_view(data.constData(), static_cast<std::size_t>(data.size())));
        if (!echo.empty()) emit dataReceived(QByteArray(echo.data(), static_cast<qsizetype>(echo.size())));
    }
    bool overflow = false;
    {
        std::lock_guard lock(m_shared->mutex);
        if (m_shared->input.size() + static_cast<std::size_t>(data.size()) > kInputLimit) {
            overflow = !m_shared->inputOverflowReported;
            m_shared->inputOverflowReported = true;
        } else {
            m_shared->input.append(data.constData(), static_cast<std::size_t>(data.size()));
            m_shared->lastInput = Clock::now();
        }
    }
    if (overflow) emit notice(tr("Input is arriving faster than the connection can send it; some typed or pasted text was dropped."));
    wakeWorker();
}

void StreamTransport::writeBinary(const QByteArray& data) {
    if (data.isEmpty() || m_state != TransportState::Open || !m_shared) return;
    {
        std::lock_guard lock(m_shared->mutex);
        m_shared->binary.append(data.constData(), static_cast<std::size_t>(data.size()));
    }
    wakeWorker();
}

void StreamTransport::setBinaryMode(bool on) {
    m_binaryMode = on;
    if (m_shared) m_shared->binaryMode = on;
}

std::size_t StreamTransport::discardPendingWrite() {
    if (!m_shared) return 0;
    std::lock_guard lock(m_shared->mutex);
    return m_shared->binary.clear();  // file-transfer bytes only; typed input is not touched
}

std::size_t StreamTransport::discardPendingInput() {
    if (!m_shared) return 0;
    std::lock_guard lock(m_shared->mutex);
    return m_shared->input.clear() + m_shared->binary.clear();
}

std::size_t StreamTransport::pendingWrite() const {
    if (!m_shared) return 0;
    std::lock_guard lock(m_shared->mutex);
    return m_shared->input.size() + m_shared->binary.size() + m_shared->taken;
}

void StreamTransport::resize(st::terminal::TerminalSize size) {
    m_size = size;
    if (!m_shared) return;
    {
        std::lock_guard lock(m_shared->mutex);
        m_shared->columns = size.columns;
        m_shared->rows = size.rows;
        m_shared->resizePending = true;
    }
    wakeWorker();
}

void StreamTransport::setOutputPaused(bool paused) {
    m_paused = paused;
    if (!m_shared) return;
    {
        std::lock_guard lock(m_shared->mutex);
        m_shared->paused = paused;
    }
    wakeWorker();
}

void StreamTransport::wakeWorker() {
    std::lock_guard lock(m_controlMutex);
    if (m_device != nullptr) m_device->wake();
}

bool StreamTransport::waitForStopped(int milliseconds) {
    QElapsedTimer t;
    t.start();
    while (m_shared && !m_shared->done) {
        if (t.elapsed() > milliseconds) return false;
        QThread::msleep(5);
    }
    if (m_worker.joinable()) m_worker.join();
    return true;
}

}  // namespace st::conn
