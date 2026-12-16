#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QStringList>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

#include "xfer/Engine.h"
#include "xfer/TransferFiles.h"
#include "xfer/Zmodem.h"

namespace st::xfer {

/// One terminal file transfer (Phase 10). The GUI-thread object owns a worker thread that runs the protocol engine and
/// all disk I/O. Bytes from the remote side are fed in (feed()); bytes for the remote side come out through output(),
/// at most as much as the owner granted with grant() (so a slow connection throttles the sender instead of filling a
/// queue). Decisions that need the user (receive this file? overwrite?) are asked with offerPending() and answered with
/// answer(); the engine waits meanwhile. Progress arrives at most ten times a second.
class TransferWorker final : public QObject {
    Q_OBJECT
public:
    enum class Direction { Receive, Send };
    struct Request {
        Kind kind = Kind::Zmodem;
        Direction direction = Direction::Receive;
        std::filesystem::path folder;                // Receive: destination folder chosen by the user
        std::optional<std::filesystem::path> xmodemTarget;  // Receive with XMODEM: the file chosen by the user
        std::vector<std::filesystem::path> files;    // Send: exactly the files the user picked
        bool escapeControl = false;                  // ZMODEM over a path that may translate control characters
        XmodemOptions xmodem;                        // XMODEM options (CRC, 1K)
        Timing timing;
    };
    struct Status {
        Engine::State state = Engine::State::Running;
        Progress progress;
        QString error;
        double bytesPerSecond = 0;
        qint64 elapsedMs = 0;
        /// Complete files that could not be put in place (another program holds them): where their data is.
        QStringList notMoved;
    };

    explicit TransferWorker(Request request, QObject* parent = nullptr);
    ~TransferWorker() override;

    void start();
    /// Bytes received from the remote side (GUI thread).
    void feed(const QByteArray& bytes);
    /// Allows `bytes` more output (GUI thread; the owner grants while the transport is keeping up).
    void grant(std::size_t bytes);
    void cancel();
    /// The user's answer to offerPending().
    void answer(Disposition disposition);
    /// Received bytes not yet processed by the engine (flow control for the owner).
    [[nodiscard]] std::size_t backlog() const;
    [[nodiscard]] bool finished() const noexcept { return m_finished.load(); }
    [[nodiscard]] const Request& request() const noexcept { return m_request; }
    [[nodiscard]] Status status() const;
    /// Bounded: waits for the worker to stop (it was asked to stop first).
    bool waitForStopped(int ms);
    /// After the end: what arrived once the protocol was over (the remote shell's output), for the terminal.
    [[nodiscard]] QByteArray takeTrailing();

signals:
    void output(const QByteArray& bytes);
    void progressChanged();
    /// The engine waits for the user: receive `name` (size, already exists?) into the destination folder?
    void offerPending(const QString& name, qint64 size, bool exists);
    void ended(bool ok, const QString& message);

private:
    void run();

    Request m_request;
    std::thread m_thread;
    mutable std::mutex m_mutex;
    std::condition_variable m_cv;
    std::string m_input;
    std::string m_trailing;  // after the end: received bytes that belong to the terminal again
    std::size_t m_credit = 0;
    bool m_stop = false;
    bool m_cancel = false;
    std::optional<Disposition> m_answer;
    Status m_status;
    std::atomic<bool> m_finished{false};
    std::atomic<bool> m_outputPosted{false};
};

}  // namespace st::xfer
