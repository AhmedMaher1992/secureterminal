#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <mutex>
#include <thread>

namespace st::terminal {

/// Asynchronous bounded raw terminal-output recorder. It records received bytes only; it never
/// observes widget input, authentication-dialog data, or clipboard contents.
class TerminalRecorder final : public QObject {
    Q_OBJECT
public:
    enum class State { Stopped, Starting, Recording, Paused, Failed };
    Q_ENUM(State)

    explicit TerminalRecorder(QObject* parent = nullptr);
    ~TerminalRecorder() override;
    TerminalRecorder(const TerminalRecorder&) = delete;
    TerminalRecorder& operator=(const TerminalRecorder&) = delete;

    [[nodiscard]] bool start(const QString& path, quint64 maxFileBytes = 100ull * 1024 * 1024,
                             int retainedFiles = 10);
    void append(const QByteArray& bytes);
    void pause();
    void resume();
    void stop();

    [[nodiscard]] State state() const noexcept { return m_state.load(std::memory_order_acquire); }
    [[nodiscard]] QString path() const { return m_path; }
    [[nodiscard]] QString errorString() const;

signals:
    void stateChanged(st::terminal::TerminalRecorder::State state);
    void failed(const QString& message);

private:
    void workerMain();
    bool rotate(std::filesystem::path& activePath, quint64& currentSize);
    void setState(State state);
    void fail(QString message);

    std::atomic<State> m_state{State::Stopped};
    QString m_path;
    QString m_error;
    quint64 m_maxFileBytes = 0;
    int m_retainedFiles = 0;
    mutable std::mutex m_mutex;
    std::condition_variable m_ready;
    std::deque<QByteArray> m_queue;
    quint64 m_queuedBytes = 0;
    bool m_stopRequested = false;
    bool m_pauseRequested = false;
    std::thread m_worker;
};

}  // namespace st::terminal
