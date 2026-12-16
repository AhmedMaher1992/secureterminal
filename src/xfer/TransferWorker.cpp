#include "xfer/TransferWorker.h"

#include <QMetaObject>

#include "common/Logger.h"
#include "sftp/LocalFiles.h"

namespace st::xfer {

namespace {
constexpr const char* kLog = "xfer";
constexpr std::size_t kOutputChunk = 64 * 1024;
}  // namespace

TransferWorker::TransferWorker(Request request, QObject* parent) : QObject(parent), m_request(std::move(request)) {}

TransferWorker::~TransferWorker() {
    {
        std::lock_guard lock(m_mutex);
        m_stop = true;
        m_cancel = !m_finished.load();
    }
    m_cv.notify_all();
    if (m_thread.joinable()) m_thread.join();  // every wait in run() ends within its 100 ms ceiling
}

void TransferWorker::start() {
    m_thread = std::thread([this] { run(); });
}

void TransferWorker::feed(const QByteArray& bytes) {
    {
        std::lock_guard lock(m_mutex);
        if (m_finished.load()) {
            if (m_trailing.size() < 64 * 1024) m_trailing.append(bytes.constData(), static_cast<std::size_t>(bytes.size()));
        } else {
            m_input.append(bytes.constData(), static_cast<std::size_t>(bytes.size()));
        }
    }
    m_cv.notify_all();
}

void TransferWorker::grant(std::size_t bytes) {
    {
        std::lock_guard lock(m_mutex);
        m_credit = std::max(m_credit, bytes);
    }
    m_cv.notify_all();
}

void TransferWorker::cancel() {
    {
        std::lock_guard lock(m_mutex);
        m_cancel = true;
    }
    m_cv.notify_all();
}

void TransferWorker::answer(Disposition disposition) {
    {
        std::lock_guard lock(m_mutex);
        m_answer = disposition;
    }
    m_cv.notify_all();
}

QByteArray TransferWorker::takeTrailing() {
    std::lock_guard lock(m_mutex);
    QByteArray out(m_trailing.data(), static_cast<qsizetype>(m_trailing.size()));
    m_trailing.clear();
    return out;
}

std::size_t TransferWorker::backlog() const {
    std::lock_guard lock(m_mutex);
    return m_input.size();
}

TransferWorker::Status TransferWorker::status() const {
    std::lock_guard lock(m_mutex);
    return m_status;
}

bool TransferWorker::waitForStopped(int ms) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (!m_finished.load()) {
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (m_thread.joinable()) m_thread.join();
    return true;
}

void TransferWorker::run() {
    // ---- the disk side and the engine live on this thread
    std::unique_ptr<FolderSink> sink;
    std::unique_ptr<PickedFilesSource> source;
    std::unique_ptr<Engine> engine;
    if (m_request.direction == Direction::Receive) {
        sink = std::make_unique<FolderSink>(m_request.folder, [this](const std::string& name, std::optional<std::uint64_t> size,
                                                                     bool exists) -> std::optional<Disposition> {
            // Every received file needs the user's consent (and an existing file is never replaced unasked).
            QMetaObject::invokeMethod(this, [this, n = QString::fromStdString(name), s = size ? static_cast<qint64>(*size) : qint64(-1), exists] {
                emit offerPending(n, s, exists);
            }, Qt::QueuedConnection);
            return std::nullopt;
        }, m_request.kind == Kind::Zmodem ? FolderSink::Resume::VerifiedOnly : FolderSink::Resume::Never);
        if (m_request.xmodemTarget) sink->setXmodemTarget(*m_request.xmodemTarget);
        // As for SFTP: waits up to two seconds for a file that is in use, and a replaced file keeps its access rights.
        sink->setMover([files = st::sftp::systemLocalFiles()](const std::filesystem::path& target, const std::filesystem::path& replacement) {
            const auto moved = files->replaceKeepingAccess(target, replacement);
            if (moved.error) ST_WARN(kLog, "a received file could not be put in place: {}", *moved.error);
            return !moved.error;
        });
    } else {
        source = std::make_unique<PickedFilesSource>(m_request.files);
    }
    ZmodemOptions zo{m_request.timing, m_request.escapeControl, 1024};
    switch (m_request.kind) {
        case Kind::Xmodem:
            engine = m_request.direction == Direction::Receive ? makeXmodemReceiver(*sink, m_request.xmodem) : makeXmodemSender(*source, m_request.xmodem);
            break;
        case Kind::Ymodem:
            engine = m_request.direction == Direction::Receive ? makeYmodemReceiver(*sink, m_request.timing) : makeYmodemSender(*source, m_request.timing);
            break;
        case Kind::Zmodem:
            engine = m_request.direction == Direction::Receive ? makeZmodemReceiver(*sink, zo) : makeZmodemSender(*source, zo);
            break;
    }
    const auto started = Clock::now();
    auto lastProgress = started;
    std::uint64_t lastBytes = 0;
    double rate = 0;
    engine->start(Clock::now());
    std::string input;
    bool producing = false;  // a streaming sender wants output credit
    for (;;) {
        std::optional<Disposition> answer;
        bool cancel = false;
        std::size_t credit = 0;
        {
            std::unique_lock lock(m_mutex);
            const auto deadline = engine->deadline();
            auto wake = Clock::now() + std::chrono::milliseconds(100);
            if (deadline && *deadline < wake) wake = *deadline;
            m_cv.wait_until(lock, wake, [&] {
                return m_stop || m_cancel || !m_input.empty() || m_answer.has_value() || (producing && m_credit > 0 && !m_outputPosted.load());
            });
            input.swap(m_input);
            answer.swap(m_answer);
            cancel = m_cancel || m_stop;
            credit = m_credit;
        }
        const auto now = Clock::now();
        if (cancel && !engine->finished()) engine->cancel();
        if (answer && engine->state() == Engine::State::AwaitingDecision && sink) {
            engine->decide(sink->resolve(*answer), now);
        }
        if (!input.empty() && !engine->finished()) {
            engine->receive(input, now);
            input.clear();
        }
        engine->tick(now);
        engine->ensureRemoteStopped();  // any end but Done: the remote program is told to stop
        // Produce only while the owner can take more (credit) and nothing posted is still in flight.
        if (credit > 0 && !m_outputPosted.load()) produce(*engine, std::min(credit, kOutputChunk * 4), now);
        std::string out = engine->takeOutput();
        if (!out.empty()) {
            {
                std::lock_guard lock(m_mutex);
                m_credit = m_credit > out.size() ? m_credit - out.size() : 0;
            }
            m_outputPosted = true;
            QMetaObject::invokeMethod(this, [this, bytes = QByteArray(out.data(), static_cast<qsizetype>(out.size()))] {
                m_outputPosted = false;
                m_cv.notify_all();  // a streaming sender may produce the next chunk
                emit output(bytes);
            }, Qt::QueuedConnection);
        }
        const auto& p = engine->progress();
        if (now - lastProgress >= std::chrono::milliseconds(100) || engine->finished()) {
            const double dt = std::chrono::duration<double>(now - lastProgress).count();
            if (dt > 0) rate = rate == 0 ? static_cast<double>(p.done - std::min(p.done, lastBytes)) / dt
                                         : 0.7 * rate + 0.3 * static_cast<double>(p.done - std::min(p.done, lastBytes)) / dt;
            lastProgress = now;
            lastBytes = p.done;
            {
                std::lock_guard lock(m_mutex);
                m_status.state = engine->state();
                m_status.progress = p;
                m_status.error = QString::fromStdString(engine->error());
                m_status.bytesPerSecond = rate;
                if (sink && engine->finished()) {
                    m_status.notMoved.clear();
                    for (const auto& path : sink->notMoved()) m_status.notMoved << QString::fromStdWString(path.wstring());
                }
                m_status.elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - started).count();
            }
            QMetaObject::invokeMethod(this, [this] { emit progressChanged(); }, Qt::QueuedConnection);
        }
        if (engine->finished()) {
            // Let the final bytes (ACK, ZFIN, "OO", the cancel sequence) leave before reporting the end.
            const bool ok = engine->state() == Engine::State::Done;
            const QString message = ok ? QString() : QString::fromStdString(engine->error());
            ST_INFO(kLog, "transfer ended: {} ({} bytes, {} files)", ok ? "done" : engine->error(), p.done, p.filesDone);
            {
                // From here on, received bytes are the terminal's again: what the engine left of its last chunk and
                // whatever was queued behind it (only after a completed transfer; otherwise they are dropped).
                std::lock_guard lock(m_mutex);
                if (ok) m_trailing = engine->takeTrailing() + m_input;
                m_input.clear();
                m_finished = true;
            }
            QMetaObject::invokeMethod(this, [this, ok, message] { emit ended(ok, message); }, Qt::QueuedConnection);
            return;
        }
        producing = engine->wantsToProduce();
    }
}

}  // namespace st::xfer
