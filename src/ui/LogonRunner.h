#pragma once

#include <QByteArray>
#include <QObject>
#include <QRegularExpression>
#include <QString>
#include <QTimer>
#include <functional>
#include <optional>
#include <vector>

#include "security/SecureString.h"
#include "sessions/Model.h"
#include "ui/OutputMatcher.h"
#include "ui/Question.h"

namespace st::ui {

/// Runs a saved session's logon actions once after login (GUI thread). It watches the terminal output (escape sequences
/// removed), waits for each step's expected text or regular expression, then emits sendRequested() with the step's text
/// or the session's saved secret. The owner writes those bytes to this pane's transport only: logon actions are never
/// broadcast. The first step that times out stops the script with a visible message; cancel() stops it at any time.
class LogonRunner : public QObject {
    Q_OBJECT
public:
    enum class State { Idle, Running, Done, Cancelled, TimedOut, Failed };
    using SecretProvider = std::function<std::optional<st::security::SecureString>()>;

    LogonRunner(std::vector<st::sessions::LogonAction> actions, SecretProvider secret, QObject* parent = nullptr);

    /// Asked once, right before the first saved-secret step sends anything. Used for unencrypted connections (Telnet,
    /// raw TCP): "no" stops the script and nothing is sent. GateAnswer::later() (the pane is locked): the script waits at
    /// this step, without a timeout, until resume() asks again.
    void setSecretGate(std::function<GateAnswer()> gate) { m_secretGate = std::move(gate); }
    [[nodiscard]] bool held() const noexcept { return m_held; }
    void resume();

    void start();
    /// Terminal output as received (raw bytes).
    void feed(const QByteArray& bytes);
    void cancel();

    [[nodiscard]] State state() const noexcept { return m_state; }
    [[nodiscard]] int step() const noexcept { return m_step; }  // 0-based index of the current step
    [[nodiscard]] int steps() const noexcept { return static_cast<int>(m_actions.size()); }
    /// One line for the pane: progress, result or why it stopped. Never contains a secret.
    [[nodiscard]] const QString& statusText() const noexcept { return m_status; }

    /// Removes escape sequences and carriage returns from terminal output (for matching; exposed for tests).
    [[nodiscard]] static QString plainText(const QByteArray& bytes, int& escapeState);

signals:
    /// Bytes to write to this pane's transport (text or the saved secret, plus Enter when configured).
    void sendRequested(const QByteArray& bytes);
    void changed();
    void finished(st::ui::LogonRunner::State state, const QString& message);

private:
    void beginStep();
    void tryMatch(OutputMatcher::Result result);
    void askGate();
    void complete(State state, const QString& message);

    std::vector<st::sessions::LogonAction> m_actions;
    SecretProvider m_secret;
    std::function<GateAnswer()> m_secretGate;
    bool m_secretGatePassed = false;
    bool m_asking = false;  // the question is open or about to be: output that arrives meanwhile is not matched
    bool m_held = false;
    State m_state = State::Idle;
    int m_step = 0;
    OutputMatcher m_matcher;   // output not consumed by earlier steps (bounded), searched incrementally
    QTimer m_timer;
    QString m_status;
};

}  // namespace st::ui
