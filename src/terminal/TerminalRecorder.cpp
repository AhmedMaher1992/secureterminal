#include "terminal/TerminalRecorder.h"

#include <algorithm>
#include <fstream>
#include <limits>

#include <QMetaObject>
#include <QThread>

namespace st::terminal {
namespace {
constexpr quint64 kQueueLimit = 8ull * 1024 * 1024;
constexpr quint64 kMaxFileLimit = 4ull * 1024 * 1024 * 1024;
constexpr int kMaxRetainedFiles = 100;
}

TerminalRecorder::TerminalRecorder(QObject* parent) : QObject(parent) {}

TerminalRecorder::~TerminalRecorder() {
    stop();
    if (m_worker.joinable() && m_worker.get_id() != std::this_thread::get_id()) m_worker.join();
}

bool TerminalRecorder::start(const QString& path, quint64 maxFileBytes, int retainedFiles) {
    if (path.trimmed().isEmpty() || maxFileBytes == 0 || maxFileBytes > kMaxFileLimit || retainedFiles < 1 ||
        retainedFiles > kMaxRetainedFiles || m_state.load() != State::Stopped) {
        return false;
    }
    if (m_worker.joinable()) m_worker.join();
    {
        std::lock_guard lock(m_mutex);
        m_path = path;
        m_error.clear();
        m_queue.clear();
        m_queuedBytes = 0;
        m_stopRequested = false;
        m_pauseRequested = false;
        m_maxFileBytes = maxFileBytes;
        m_retainedFiles = retainedFiles;
    }
    setState(State::Starting);
    m_worker = std::thread([this] { workerMain(); });
    return true;
}

void TerminalRecorder::append(const QByteArray& bytes) {
    const State recorderState = m_state.load(std::memory_order_acquire);
    if (bytes.isEmpty() || (recorderState != State::Recording && recorderState != State::Starting)) return;
    bool overflow = false;
    {
        std::lock_guard lock(m_mutex);
        if (m_pauseRequested || m_stopRequested) return;
        if (static_cast<quint64>(bytes.size()) > kQueueLimit - m_queuedBytes) {
            m_stopRequested = true;
            overflow = true;
            m_ready.notify_one();
        } else {
            m_queue.push_back(bytes);
            m_queuedBytes += static_cast<quint64>(bytes.size());
        }
    }
    if (overflow) {
        fail(QStringLiteral("Terminal recording stopped: the disk writer exceeded its 8 MiB queue; queued data was drained."));
        return;
    }
    m_ready.notify_one();
}

void TerminalRecorder::pause() {
    {
        std::lock_guard lock(m_mutex);
        if (m_state.load() != State::Recording) return;
        m_pauseRequested = true;
    }
    setState(State::Paused);
}

void TerminalRecorder::resume() {
    {
        std::lock_guard lock(m_mutex);
        if (m_state.load() != State::Paused) return;
        m_pauseRequested = false;
    }
    setState(State::Recording);
    m_ready.notify_one();
}

void TerminalRecorder::stop() {
    {
        std::lock_guard lock(m_mutex);
        if (!m_worker.joinable()) {
            if (m_state.load() != State::Failed) setState(State::Stopped);
            return;
        }
        m_stopRequested = true;
    }
    m_ready.notify_one();
}

void TerminalRecorder::setState(State state) {
    m_state.store(state, std::memory_order_release);
    if (QThread::currentThread() == thread()) {
        emit stateChanged(state);
    } else {
        QMetaObject::invokeMethod(this, [this, state] { emit stateChanged(state); }, Qt::QueuedConnection);
    }
}

QString TerminalRecorder::errorString() const {
    std::lock_guard lock(m_mutex);
    return m_error;
}

void TerminalRecorder::fail(QString message) {
    {
        std::lock_guard lock(m_mutex);
        m_error = std::move(message);
    }
    m_state.store(State::Failed, std::memory_order_release);
    const QString error = errorString();
    QMetaObject::invokeMethod(this, [this, error] {
        emit failed(error);
        emit stateChanged(State::Failed);
    }, Qt::QueuedConnection);
}

bool TerminalRecorder::rotate(std::filesystem::path& activePath, quint64& currentSize) {
    std::error_code ec;
    if (m_retainedFiles <= 1) {
        std::filesystem::remove(activePath, ec);
        currentSize = 0;
        return !ec;
    }
    auto oldest = activePath;
    oldest += L"." + std::to_wstring(m_retainedFiles - 1);
    std::filesystem::remove(oldest, ec);
    if (ec) return false;
    for (int index = m_retainedFiles - 2; index >= 1; --index) {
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

void TerminalRecorder::workerMain() {
    std::filesystem::path activePath(m_path.toStdWString());
    std::error_code ec;
    if (!activePath.parent_path().empty()) std::filesystem::create_directories(activePath.parent_path(), ec);
    if (ec) {
        fail(QStringLiteral("Cannot create log directory: %1").arg(QString::fromStdString(ec.message())));
        return;
    }
    std::ofstream file(activePath, std::ios::binary | std::ios::trunc);
    if (!file) {
        fail(QStringLiteral("Cannot open terminal log file for writing."));
        return;
    }
    quint64 currentSize = std::filesystem::file_size(activePath, ec);
    if (ec) currentSize = 0;
    setState(State::Recording);
    for (;;) {
        QByteArray chunk;
        {
            std::unique_lock lock(m_mutex);
            m_ready.wait(lock, [this] { return m_stopRequested || (!m_pauseRequested && !m_queue.empty()); });
            if (!m_queue.empty()) {
                chunk = std::move(m_queue.front());
                m_queuedBytes -= static_cast<quint64>(chunk.size());
                m_queue.pop_front();
            } else if (m_stopRequested) {
                break;
            }
        }
        if (chunk.isEmpty()) continue;
        qsizetype offset = 0;
        while (offset < chunk.size()) {
            if (currentSize >= m_maxFileBytes) {
                file.flush();
                file.close();
                if (!rotate(activePath, currentSize)) {
                    fail(QStringLiteral("Terminal log rotation failed."));
                    return;
                }
                file.open(activePath, std::ios::binary | std::ios::app);
                if (!file) {
                    fail(QStringLiteral("Cannot reopen terminal log after rotation."));
                    return;
                }
            }
            const quint64 room = m_maxFileBytes - currentSize;
            const auto amount = static_cast<std::streamsize>(std::min<quint64>(room, static_cast<quint64>(chunk.size() - offset)));
            file.write(chunk.constData() + offset, amount);
            if (!file) {
                fail(QStringLiteral("Writing terminal log failed; recording stopped."));
                return;
            }
            offset += static_cast<qsizetype>(amount);
            currentSize += static_cast<quint64>(amount);
        }
    }
    file.flush();
    if (!file) {
        fail(QStringLiteral("Flushing terminal log failed."));
        return;
    }
    if (m_state.load() != State::Failed) setState(State::Stopped);
}

}  // namespace st::terminal
