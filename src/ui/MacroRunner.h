#pragma once

#include <QByteArray>
#include <QObject>
#include <QRegularExpression>
#include <QString>
#include <QTimer>
#include <functional>
#include <optional>

#include "security/SecureString.h"
#include "sessions/Model.h"
#include "ui/OutputMatcher.h"

namespace st::term {
struct KeyEvent;
}

namespace st::ui {

/// Runs one macro in one pane (GUI thread). Built like LogonRunner: the pane's output (escape sequences removed) is
/// matched for wait steps by an OutputMatcher (incremental, with a runtime budget), a match consumes the output up to
/// it, every wait has its own timeout, and cancel() stops it at any time. Everything it sends goes through the Sink to
/// this pane only; a macro never reaches another pane on its own. Steps come from a fixed vocabulary (sessions::MacroStepKind): nothing is evaluated, expanded or executed, and
/// nothing reaches a shell except as typed text.
class MacroRunner : public QObject {
    Q_OBJECT
public:
    enum class State { Idle, Running, Done, Cancelled, TimedOut, Failed };

    struct Sink {
        std::function<void(const QByteArray&)> send;           // bytes to this pane's connection
        std::function<void(const st::term::KeyEvent&)> key;    // a key, encoded in the pane's current input modes
        /// When set, everything goes through the pane's send queue instead of `send` and `key`: `done` is called once, with
        /// false and the reason when it was not sent completely; the macro goes on only then. `owner`: for cancelling.
        std::function<void(const void* owner, const QByteArray& bytes, bool secret, std::function<void(bool complete, const QString& why)> done)> queue;
        std::function<QByteArray(const st::term::KeyEvent&)> encode;  // with `queue`: the bytes of a key in the pane's modes
        /// The saved secret of the pane's own saved session, read when a credential step runs (nullopt: none).
        std::function<std::optional<st::security::SecureString>()> secret;
        /// Asked once, before the first credential step sends anything over an unencrypted connection (nullptr: the
        /// connection is encrypted). False stops the macro and nothing is sent.
        std::function<bool()> secretGate;
        /// True while a file transfer owns the pane: the macro stops instead of sending.
        std::function<bool()> blocked;
    };

    MacroRunner(st::sessions::Macro macro, Sink sink, QObject* parent = nullptr);

    void start();
    /// Terminal output as received (raw bytes).
    void feed(const QByteArray& bytes);
    /// Stops the macro; `why` (optional) becomes the status text.
    void cancel(const QString& why = {});

    [[nodiscard]] State state() const noexcept { return m_state; }
    [[nodiscard]] bool running() const noexcept { return m_state == State::Running; }
    [[nodiscard]] int step() const noexcept { return m_step; }  // 0-based index of the current step
    [[nodiscard]] int steps() const noexcept { return static_cast<int>(m_macro.steps.size()); }
    [[nodiscard]] QString name() const { return QString::fromStdString(m_macro.name); }
    /// One line for the pane: progress, result or why it stopped. Never contains sent text or a secret.
    [[nodiscard]] const QString& statusText() const noexcept { return m_status; }

    /// The bytes a key name of a SendKey step stands for when it is a control character ("Ctrl+C" -> 0x03), else
    /// nullopt (named keys such as "Up" are encoded by the terminal, which knows the cursor-key mode).
    [[nodiscard]] static std::optional<char> controlByte(const std::string& keyName);
    /// The key event of a named key ("Enter", "Up", "F5"); nullopt for control characters and unknown names.
    [[nodiscard]] static std::optional<st::term::KeyEvent> keyEvent(const std::string& keyName);

signals:
    void changed();
    void finished(st::ui::MacroRunner::State state, const QString& message);

private:
    void askGate();
    void emitBytes(const QByteArray& bytes, bool secret);
    void advance();       // runs steps until one has to wait (or the macro ends)
    /// The current wait step's search result: true when it matched; a search over the runtime budget stops the macro.
    bool handle(OutputMatcher::Result result);
    void complete(State state, const QString& message);
    [[nodiscard]] QString prefix() const;

    st::sessions::Macro m_macro;
    Sink m_sink;
    bool m_secretGatePassed = false;
    State m_state = State::Idle;
    int m_step = 0;
    bool m_waiting = false;   // the current step is a wait or a pause
    OutputMatcher m_matcher;  // output since the macro started, minus what earlier waits consumed (bounded)
    QTimer m_timer;
    QString m_status;
    bool m_advancing = false;
    bool m_sending = false;   // the queue has not finished what this step sent
    bool m_asking = false;    // the unencrypted-connection question is open or about to be
};

}  // namespace st::ui
