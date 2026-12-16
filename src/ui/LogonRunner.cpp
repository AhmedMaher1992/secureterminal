#include "ui/LogonRunner.h"
#include "ui/SecretBytes.h"

#include <QPointer>

#include "common/Logger.h"

namespace st::ui {

namespace {
QString shortened(const std::string& s) {
    QString t = QString::fromStdString(s);
    return t.size() > 40 ? t.left(37) + QStringLiteral("...") : t;
}
}  // namespace

LogonRunner::LogonRunner(std::vector<st::sessions::LogonAction> actions, SecretProvider secret, QObject* parent)
    : QObject(parent), m_actions(std::move(actions)), m_secret(std::move(secret)) {
    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, [this] {
        const auto& a = m_actions[static_cast<std::size_t>(m_step)];
        complete(State::TimedOut, tr("Logon action %1 of %2 stopped: \"%3\" did not appear within %4 s.")
                                      .arg(m_step + 1)
                                      .arg(steps())
                                      .arg(shortened(a.expect))
                                      .arg(a.timeoutMs / 1000.0));
    });
}

QString LogonRunner::plainText(const QByteArray& bytes, int& state) {
    return QString::fromUtf8(OutputMatcher::plainBytes(bytes, state));
}

void LogonRunner::start() {
    if (m_state != State::Idle) return;
    if (m_actions.empty()) {
        complete(State::Done, tr("No logon actions."));
        return;
    }
    m_state = State::Running;
    m_step = 0;
    ST_INFO("logon", "running {} logon action(s)", m_actions.size());
    beginStep();
}

void LogonRunner::beginStep() {
    if (m_state != State::Running) return;
    if (m_step >= steps()) {
        complete(State::Done, tr("Logon actions finished (%1 step(s)).").arg(steps()));
        return;
    }
    const auto& a = m_actions[static_cast<std::size_t>(m_step)];
    if (!a.expect.empty()) m_matcher.setPattern(QString::fromStdString(a.expect), a.regex);
    m_status = a.expect.empty() ? tr("Logon action %1 of %2: sending").arg(m_step + 1).arg(steps())
                                : tr("Logon action %1 of %2: waiting for \"%3\"").arg(m_step + 1).arg(steps()).arg(shortened(a.expect));
    emit changed();
    m_timer.start(a.timeoutMs);
    tryMatch(a.expect.empty() ? OutputMatcher::Result::Matched : m_matcher.search());
}

void LogonRunner::feed(const QByteArray& bytes) {
    if (m_state != State::Running) return;
    const auto result = m_matcher.feed(bytes);  // without a pattern (a question is open) it is only kept for the later steps
    if (!m_asking && !m_held) tryMatch(result);
}

void LogonRunner::tryMatch(OutputMatcher::Result result) {
    if (m_state == State::Running && m_step < steps()) {
        const auto& a = m_actions[static_cast<std::size_t>(m_step)];
        if (result == OutputMatcher::Result::OverBudget) {
            complete(State::Failed, tr("Logon action %1 of %2 stopped: matching \"%3\" took more than %4 ms of every %5 ms of output, "
                                       "too slow for this much output.")
                                        .arg(m_step + 1)
                                        .arg(steps())
                                        .arg(shortened(a.expect))
                                        .arg(OutputMatcher::kBudgetMs, 0, 'f', 0)
                                        .arg(OutputMatcher::kBudgetWindowMs));
            return;
        }
        if (result != OutputMatcher::Result::Matched) return;
        m_timer.stop();  // the matcher consumed the output up to the match: the next step only sees what followed
        QByteArray bytes;
        if (a.sendKind == st::sessions::LogonSendKind::SavedSecret) {
            if (m_secretGate && !m_secretGatePassed) {
                askGate();
                return;
            }
            auto secret = m_secret ? m_secret() : std::nullopt;
            if (!secret) {
                complete(State::Failed, tr("Logon action %1 of %2 stopped: this session has no saved secret to send.").arg(m_step + 1).arg(steps()));
                return;
            }
            bytes = secretBytes(*secret, a.appendEnter);  // one allocation of the final size
            secret.reset();                               // wiped (SecureString): only `bytes` holds it now
        } else {
            bytes = QByteArray::fromStdString(a.sendText);
            if (a.appendEnter) bytes.append('\r');
        }
        const bool sendsSecret = a.sendKind == st::sessions::LogonSendKind::SavedSecret;
        ST_INFO("logon", "logon action {} of {} matched; sending {}", m_step + 1, steps(), sendsSecret ? "the saved secret" : "text");
        emit sendRequested(bytes);  // receivers copy during the call (the session hands it to the transport)
        if (sendsSecret) wipeSent(bytes);  // in place, also if a receiver kept a shared reference
        ++m_step;
        beginStep();
        return;  // beginStep() matched the next step against what is left, if anything
    }
}

// Never from tryMatch() itself: that runs inside the connection's delivery of output, and the question runs an event loop in
// which the pane, and the connection with it, can go.
void LogonRunner::askGate() {
    m_asking = true;
    m_matcher.setPattern({}, false);  // this step has matched: what arrives from now on belongs to the later ones
    QTimer::singleShot(0, this, [this] {
        if (m_state != State::Running) return;
        const QPointer<LogonRunner> self(this);
        const auto gate = m_secretGate;
        const GateAnswer answer = gate();
        if (!self) return;
        m_asking = false;
        if (m_state != State::Running) return;  // the connection ended meanwhile
        if (answer.held()) {
            m_held = true;
            m_status = tr("Logon action %1 of %2 waits until the session is unlocked").arg(m_step + 1).arg(steps());
            emit changed();
            return;
        }
        if (!answer.yes()) {
            complete(State::Failed, tr("Logon action %1 of %2 stopped: the saved secret was not sent over the unencrypted connection.")
                                        .arg(m_step + 1)
                                        .arg(steps()));
            return;
        }
        m_secretGatePassed = true;
        tryMatch(OutputMatcher::Result::Matched);  // the step had matched; only the answer was missing
    });
}

void LogonRunner::resume() {
    if (!m_held) return;
    m_held = false;
    askGate();
}

void LogonRunner::cancel() {
    if (m_state != State::Running) return;
    complete(State::Cancelled, tr("Logon actions cancelled at step %1 of %2.").arg(m_step + 1).arg(steps()));
}

void LogonRunner::complete(State state, const QString& message) {
    m_timer.stop();
    m_held = false;
    m_state = state;
    m_status = message;
    m_matcher.clear();
    ST_INFO("logon", "logon actions ended: {}", message.toStdString());
    emit changed();
    emit finished(state, message);
}

}  // namespace st::ui
