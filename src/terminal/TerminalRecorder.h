#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>
#include <memory>
#include <thread>

namespace st::terminal {

/// Asynchronous bounded raw terminal-output recorder. It records received bytes only; it never
/// observes widget input, authentication-dialog data, or clipboard contents.
///
/// Threading: the recorder belongs to the thread that created it (the owner, normally the GUI thread). Every public
/// function is an owner-thread call (TerminalSession appends from its parse slice). One worker thread per recording
/// writes the file. state() changes only on the owner thread and always together with stateChanged()/failed(), so a
/// caller that sees State::Failed has also received failed().
///
/// Memory: data waiting for the disk (queued or being written) grows on demand up to a hard cap (kQueueHardCap,
/// 64 MiB). The writer drains the queue in batches of up to 4 MiB through a 1 MiB stream buffer. If the disk falls so
/// far behind that the cap is reached, recording fails visibly and what was already queued is still written.
/// append() never waits for the disk, and neither do stop(), a restart or the destructor: a recording that still has
/// data to write is detached and its worker finishes on its own.
class TerminalRecorder final : public QObject {
    Q_OBJECT
public:
    enum class State { Stopped, Starting, Recording, Paused, Failed };
    Q_ENUM(State)

    static constexpr quint64 kQueueHardCap = 64ull * 1024 * 1024;

    explicit TerminalRecorder(QObject* parent = nullptr);
    ~TerminalRecorder() override;
    TerminalRecorder(const TerminalRecorder&) = delete;
    TerminalRecorder& operator=(const TerminalRecorder&) = delete;

    /// Starts a new recording. Allowed when the recorder is Stopped or Failed (a failed recording can be restarted).
    [[nodiscard]] bool start(const QString& path, quint64 maxFileBytes = 100ull * 1024 * 1024,
                             int retainedFiles = 10);
    void append(const QByteArray& bytes);
    void pause();
    void resume();
    void stop();

    [[nodiscard]] State state() const noexcept { return m_state; }
    [[nodiscard]] QString path() const { return m_path; }
    [[nodiscard]] QString errorString() const;

    /// Diagnostics for tests and benchmarks: the most data that waited for the disk at once in this recording.
    [[nodiscard]] quint64 peakQueuedBytes() const;
    /// Test hook: a smaller cap than kQueueHardCap for the next start() (0 = the default).
    void setQueueCapForTesting(quint64 bytes);

    struct Shared;  // state shared with the worker; defined in the .cpp

signals:
    void stateChanged(st::terminal::TerminalRecorder::State state);
    void failed(const QString& message);

private:
    /// Owner thread: change the visible state and emit stateChanged().
    void publish(State state);
    /// Owner thread, from a queued call of the worker: apply a state change of recording `generation`.
    void applyFromWorker(quint64 generation, State state);
    /// Stops the current worker without waiting: joins it if it has finished, otherwise detaches it.
    void releaseWorker();

    State m_state = State::Stopped;
    quint64 m_generation = 0;
    quint64 m_queueCap = kQueueHardCap;
    QString m_path;
    std::shared_ptr<Shared> m_shared;
    std::thread m_worker;
};

}  // namespace st::terminal
