#pragma once

#include <QByteArray>
#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QTimer>
#include <deque>
#include <functional>
#include <memory>
#include <optional>

#include "sessions/Model.h"
#include "ui/OutputMatcher.h"

namespace st::ui {

/// Text that is produced while it is being sent (a file that is read on another thread). GUI thread.
class SendSource {
public:
    virtual ~SendSource() = default;
    /// At most `max` more bytes, as they are to be sent. Empty and not atEnd(): not read yet, onReady follows.
    virtual QByteArray take(qsizetype max) = 0;
    [[nodiscard]] virtual bool atEnd() const = 0;
    /// Set: reading failed; nothing more will come.
    [[nodiscard]] virtual QString error() const = 0;
    /// -1: not known.
    [[nodiscard]] virtual qint64 totalBytes() const = 0;
    std::function<void()> onReady;
};

/// Everything that is sent into one pane without being typed passes through here: paste, buttons, macros, commands, files
/// (docs/terminal/send-queue.md). The queue paces it, holds it back at password prompts and behind slow connections, and throws
/// the rest away when the pane is locked, its connection ends or a file transfer starts. The rules are asked before every
/// write, so no caller can forget them. GUI thread; owned by ActiveTerminal.
class SendQueue final : public QObject {
    Q_OBJECT
public:
    enum class Prompt { None, Secret, Unknown };  // Unknown: output is still being worked through
    struct Rules {
        /// Why nothing may be sent now (locked, not connected, a transfer runs); nullopt: it may.
        std::function<std::optional<QString>()> refused;
        /// Whether the pane asks for a password or a code (terminal/SecretPrompt).
        std::function<Prompt()> prompt;
        std::function<void(const QByteArray& bytes, bool binary)> write;
        /// What the connection has accepted and not sent yet.
        std::function<std::size_t()> unsent;
        /// Drops that; returns how much it was. May be empty (tests).
        std::function<std::size_t()> discard;
    };
    struct Outcome {
        bool complete = false;
        int lines = 0;       // line ends that were sent
        int totalLines = 0;  // 0: not known
        qint64 bytes = 0;
        QString reason;      // why it stopped
    };
    struct Job {
        QString what;      // for the bar: "paste", "button \"Deploy\"". Never the text itself
        QByteArray bytes;  // as sent (line ends are CR)
        std::unique_ptr<SendSource> source;  // instead of `bytes`
        st::sessions::SendPacing pacing;
        /// The user sends this now into the pane in front: its first line may be the answer to a password prompt.
        bool answersPrompt = true;
        bool binary = false;  // a file byte for byte: no lines, no newline mapping by the connection
        bool verbatim = false;  // text whose line ends stay as they are: no newline mapping by the connection, but paced by lines
        bool secret = false;  // wiped after use
        bool quiet = false;   // the sender reports for itself (a macro)
        const void* owner = nullptr;  // for cancel()
        std::function<void(const Outcome&)> done;  // once; before send() returns when everything went out at once
    };

    explicit SendQueue(Rules rules, QObject* parent = nullptr);
    ~SendQueue() override;

    /// Without a delay and with nothing before it, the text is written before this returns. False (and `why`): refused.
    bool send(Job job, QString* why = nullptr);
    /// What the user typed. True: the queue keeps it until the line that is being sent has ended. False: send it now.
    /// Ctrl+C stops the queue and is never kept.
    [[nodiscard]] bool typed(const QByteArray& bytes);
    /// Throws away what is left, says so, and calls every `done`.
    void stop(const QString& reason);
    /// Drops what `owner` sent and is not out yet, silently; what others sent goes on.
    void cancel(const void* owner);
    /// Output of the connection, for the prompt a line waits for.
    void feed(const QByteArray& bytes);

    [[nodiscard]] bool busy() const noexcept { return m_current != nullptr || !m_waiting.empty(); }
    /// Text for the bar: progress, what it waits for, or why it stopped; empty when there is nothing to show.
    [[nodiscard]] QString statusText() const;
    /// The last text was thrown away in part; stays until the next one or until dismissed.
    [[nodiscard]] const QString& notice() const noexcept { return m_notice; }
    void dismiss();
    /// Bytes held here (not yet given to the connection).
    [[nodiscard]] qint64 heldBytes() const;

    static constexpr qsizetype kPiece = 64 * 1024;
    static constexpr std::size_t kUnsentHigh = 256 * 1024;
    /// A text counts as sent when the connection holds no more than this. Until then it can be cancelled.
    static constexpr std::size_t kTail = 512;
    static constexpr std::size_t kMaxJobs = 100;

signals:
    void changed();
    /// Something was thrown away (`text` says what and why, never the content).
    void stopped(const QString& text);

private:
    enum class Wait { Nothing, Pace, Prompt, Secret, Slow, Source };
    struct Active {
        Job job;
        qsizetype offset = 0;
        int lines = 0;
        int totalLines = 0;
        qint64 sent = 0;
        bool first = true;       // nothing of it was written yet
        bool direct = false;     // begun by the call that brought it: who called has just looked at the pane
        bool lineStart = true;   // the next byte starts a line
        bool handedOver = false;  // all of it is with the connection, which has not sent it yet
    };
    void pump(bool direct = false);
    [[nodiscard]] QByteArray nextPiece();
    [[nodiscard]] bool exhausted() const;
    void finish(bool complete, const QString& reason);
    void write(const QByteArray& bytes, bool binary);
    void flushTyped();
    void waitFor(Wait wait, int ms);
    [[nodiscard]] QString describe(const Active& a) const;
    static void wipe(Job& job);

    Rules m_rules;
    std::deque<Job> m_waiting;
    std::unique_ptr<Active> m_current;
    QByteArray m_typed;
    OutputMatcher m_matcher;
    QTimer m_timer;
    QElapsedTimer m_gap;      // since the last paced write
    int m_gapMs = 0;          // the pause that follows it, also before the next job
    QElapsedTimer m_unknown;  // since the screen has been behind the output
    Wait m_wait = Wait::Nothing;
    bool m_pumping = false;
    QString m_notice;
    QElapsedTimer m_changed;  // the bar is told at most every 50 ms
    QTimer m_changeTimer;
    void touch();
};

}  // namespace st::ui
