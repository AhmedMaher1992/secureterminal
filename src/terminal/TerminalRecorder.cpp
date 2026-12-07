#include "terminal/TerminalRecorder.h"

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <vector>

#include <QMetaObject>

namespace st::terminal {
namespace {
constexpr quint64 kMaxFileLimit = 4ull * 1024 * 1024 * 1024;
constexpr int kMaxRetainedFiles = 100;
// The writer takes at most this much queued data per batch; it stays counted against the cap until it is on disk.
constexpr quint64 kBatchBytes = 4ull * 1024 * 1024;
// Stream buffer of the log file: small chunks (one parse slice each) reach the disk in few large writes.
constexpr std::size_t kFileBuffer = 1024 * 1024;
}  // namespace

struct TerminalRecorder::Shared {
    // Fixed at start().
    std::filesystem::path path;
    quint64 maxFileBytes = 0;
    int retainedFiles = 0;
    quint64 cap = kQueueHardCap;
    quint64 generation = 0;

    std::mutex mutex;  // guards everything below
    std::condition_variable ready;
    std::deque<QByteArray> queue;
    quint64 pendingBytes = 0;  // queued + taken by the writer but not yet written
    quint64 peakPendingBytes = 0;
    bool stopRequested = false;
    bool pauseRequested = false;
    bool failed = false;
    bool workerDone = false;
    QString error;
    TerminalRecorder* owner = nullptr;  // cleared when the recorder lets go of this recording

    /// Caller holds the mutex.
    void markFailed(QString message) {
        if (failed) return;
        failed = true;
        error = std::move(message);
    }
    /// Caller holds the mutex: queue a state change for the owner thread. The owner cannot be destroyed meanwhile
    /// because it clears `owner` under this mutex first; Qt drops queued calls to a destroyed context object.
    void postLocked(State state) {
        if (owner == nullptr) return;
        TerminalRecorder* target = owner;
        const quint64 gen = generation;
        QMetaObject::invokeMethod(target, [target, gen, state] { target->applyFromWorker(gen, state); }, Qt::QueuedConnection);
    }
};

namespace {
using Shared = TerminalRecorder::Shared;

bool rotate(const Shared& s, std::filesystem::path& activePath, quint64& currentSize) {
    std::error_code ec;
    if (s.retainedFiles <= 1) {
        std::filesystem::remove(activePath, ec);
        currentSize = 0;
        return !ec;
    }
    auto oldest = activePath;
    oldest += L"." + std::to_wstring(s.retainedFiles - 1);
    std::filesystem::remove(oldest, ec);
    if (ec) return false;
    for (int index = s.retainedFiles - 2; index >= 1; --index) {
        auto from = activePath;
        from += L"." + std::to_wstring(index);
        auto to = activePath;
        to += L"." + std::to_wstring(index + 1);
        if (std::filesystem::exists(from, ec) && !ec) {
            std::filesystem::rename(from, to, ec);
            if (ec) return false;
        }
    }
    auto first = activePath;
    first += L".1";
    std::filesystem::remove(first, ec);
    ec.clear();
    if (std::filesystem::exists(activePath, ec) && !ec) {
        std::filesystem::rename(activePath, first, ec);
        if (ec) return false;
    }
    currentSize = 0;
    return true;
}

/// Writes the recording; returns an error message, or an empty string when it ended normally.
QString writeRecording(Shared& s) {
    std::filesystem::path activePath = s.path;
    std::error_code ec;
    if (!activePath.parent_path().empty()) std::filesystem::create_directories(activePath.parent_path(), ec);
    if (ec) return QStringLiteral("Cannot create log directory: %1").arg(QString::fromStdString(ec.message()));
    const auto streamBuffer = std::make_unique<char[]>(kFileBuffer);
    std::ofstream file;
    file.rdbuf()->pubsetbuf(streamBuffer.get(), static_cast<std::streamsize>(kFileBuffer));
    file.open(activePath, std::ios::binary | std::ios::trunc);
    if (!file) return QStringLiteral("Cannot open terminal log file for writing.");
    quint64 currentSize = std::filesystem::file_size(activePath, ec);
    if (ec) currentSize = 0;
    {
        std::lock_guard lock(s.mutex);
        s.postLocked(TerminalRecorder::State::Recording);
    }

    std::vector<QByteArray> batch;
    for (;;) {
        quint64 batchBytes = 0;
        batch.clear();
        {
            std::unique_lock lock(s.mutex);
            s.ready.wait(lock, [&s] { return s.stopRequested || (!s.pauseRequested && !s.queue.empty()); });
            if (s.queue.empty()) break;  // stop requested and nothing left to write
            while (!s.queue.empty() &&
                   (batch.empty() || batchBytes + static_cast<quint64>(s.queue.front().size()) <= kBatchBytes)) {
                batchBytes += static_cast<quint64>(s.queue.front().size());
                batch.push_back(std::move(s.queue.front()));
                s.queue.pop_front();
            }
        }
        for (const QByteArray& chunk : batch) {
            qsizetype offset = 0;
            while (offset < chunk.size()) {
                if (currentSize >= s.maxFileBytes) {
                    file.flush();
                    file.close();
                    if (!rotate(s, activePath, currentSize)) return QStringLiteral("Terminal log rotation failed.");
                    file.open(activePath, std::ios::binary | std::ios::app);
                    if (!file) return QStringLiteral("Cannot reopen terminal log after rotation.");
                }
                const quint64 room = s.maxFileBytes - currentSize;
                const auto amount = static_cast<std::streamsize>(std::min<quint64>(room, static_cast<quint64>(chunk.size() - offset)));
                file.write(chunk.constData() + offset, amount);
                if (!file) return QStringLiteral("Writing terminal log failed; recording stopped.");
                offset += static_cast<qsizetype>(amount);
                currentSize += static_cast<quint64>(amount);
            }
        }
        std::lock_guard lock(s.mutex);
        s.pendingBytes -= batchBytes;
    }
    file.flush();
    if (!file) return QStringLiteral("Flushing terminal log failed.");
    file.close();
    return {};
}

void workerMain(const std::shared_ptr<Shared>& shared) {
    const QString error = writeRecording(*shared);
    std::lock_guard lock(shared->mutex);
    if (!error.isEmpty()) shared->markFailed(error);
    shared->stopRequested = true;
    shared->queue.clear();
    shared->pendingBytes = 0;
    shared->workerDone = true;
    // Decided under the mutex: an overflow reported by append() can never end as Stopped.
    shared->postLocked(shared->failed ? TerminalRecorder::State::Failed : TerminalRecorder::State::Stopped);
}
}  // namespace

TerminalRecorder::TerminalRecorder(QObject* parent) : QObject(parent) {}

TerminalRecorder::~TerminalRecorder() { releaseWorker(); }

void TerminalRecorder::releaseWorker() {
    if (!m_shared) return;
    bool done = false;
    {
        std::lock_guard lock(m_shared->mutex);
        m_shared->owner = nullptr;
        m_shared->stopRequested = true;
        m_shared->pauseRequested = false;  // a paused recording still writes what it had queued
        done = m_shared->workerDone;
    }
    m_shared->ready.notify_one();
    if (m_worker.joinable()) {
        if (done) m_worker.join();
        else m_worker.detach();  // it owns a reference to the shared state and finishes writing on its own
    }
    m_shared.reset();
}

void TerminalRecorder::setQueueCapForTesting(quint64 bytes) {
    m_queueCap = bytes == 0 ? kQueueHardCap : std::min(bytes, kQueueHardCap);
}

bool TerminalRecorder::start(const QString& path, quint64 maxFileBytes, int retainedFiles) {
    if (path.trimmed().isEmpty() || maxFileBytes == 0 || maxFileBytes > kMaxFileLimit || retainedFiles < 1 ||
        retainedFiles > kMaxRetainedFiles || (m_state != State::Stopped && m_state != State::Failed)) {
        return false;
    }
    releaseWorker();
    auto shared = std::make_shared<Shared>();
    shared->path = std::filesystem::path(path.toStdWString());
    shared->maxFileBytes = maxFileBytes;
    shared->retainedFiles = retainedFiles;
    shared->cap = m_queueCap;
    shared->generation = ++m_generation;
    shared->owner = this;
    m_shared = shared;
    m_path = path;
    publish(State::Starting);
    m_worker = std::thread([shared] { workerMain(shared); });
    return true;
}

void TerminalRecorder::append(const QByteArray& bytes) {
    if (bytes.isEmpty() || !m_shared || (m_state != State::Recording && m_state != State::Starting)) return;
    Shared& s = *m_shared;
    {
        std::lock_guard lock(s.mutex);
        if (s.pauseRequested || s.stopRequested || s.failed) return;
        if (static_cast<quint64>(bytes.size()) <= s.cap - s.pendingBytes) {
            s.queue.push_back(bytes);
            s.pendingBytes += static_cast<quint64>(bytes.size());
            s.peakPendingBytes = std::max(s.peakPendingBytes, s.pendingBytes);
        } else {
            s.stopRequested = true;
            s.markFailed(QStringLiteral("Terminal recording stopped: the disk fell %1 MiB behind (the recorder's memory "
                                        "limit); the data queued before that was written.")
                             .arg(s.cap / (1024 * 1024)));
            s.postLocked(State::Failed);
        }
    }
    s.ready.notify_one();
}

void TerminalRecorder::pause() {
    if (m_state != State::Recording || !m_shared) return;
    {
        std::lock_guard lock(m_shared->mutex);
        if (m_shared->failed || m_shared->stopRequested) return;
        m_shared->pauseRequested = true;
    }
    publish(State::Paused);
}

void TerminalRecorder::resume() {
    if (m_state != State::Paused || !m_shared) return;
    {
        std::lock_guard lock(m_shared->mutex);
        m_shared->pauseRequested = false;
    }
    m_shared->ready.notify_one();
    publish(State::Recording);
}

void TerminalRecorder::stop() {
    if (!m_shared) {
        if (m_state != State::Failed) publish(State::Stopped);
        return;
    }
    {
        std::lock_guard lock(m_shared->mutex);
        m_shared->stopRequested = true;
        m_shared->pauseRequested = false;  // what was queued before a pause is still written
    }
    m_shared->ready.notify_one();
}

void TerminalRecorder::publish(State state) {
    if (m_state == state) return;
    m_state = state;
    emit stateChanged(state);
}

void TerminalRecorder::applyFromWorker(quint64 generation, State state) {
    if (generation != m_generation) return;  // a change of an earlier recording
    switch (state) {
        case State::Recording:
            if (m_state == State::Starting) publish(State::Recording);
            break;
        case State::Stopped:
            if (m_state != State::Failed) publish(State::Stopped);
            break;
        case State::Failed:
            if (m_state != State::Failed) {
                m_state = State::Failed;
                emit failed(errorString());
                emit stateChanged(State::Failed);
            }
            break;
        default:
            break;
    }
}

QString TerminalRecorder::errorString() const {
    if (!m_shared) return {};
    std::lock_guard lock(m_shared->mutex);
    return m_shared->error;
}

quint64 TerminalRecorder::peakQueuedBytes() const {
    if (!m_shared) return 0;
    std::lock_guard lock(m_shared->mutex);
    return m_shared->peakPendingBytes;
}

}  // namespace st::terminal
