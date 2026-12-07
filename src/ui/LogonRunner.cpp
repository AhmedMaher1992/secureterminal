#include "ui/LogonRunner.h"

#include "common/Logger.h"

namespace st::ui {

namespace {
constexpr qsizetype kWindowLimit = 64 * 1024;  // only the newest output is kept for matching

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
    // States: 0 text, 1 after ESC, 2 CSI, 3 OSC/DCS string, 4 ESC inside a string (possible ST).
    QByteArray out;
    out.reserve(bytes.size());
    for (const char ch : bytes) {
        const auto c = static_cast<unsigned char>(ch);
        switch (state) {
            case 0:
                if (c == 0x1b) state = 1;
                else if (c == '\r' || c == 0x07 || c == 0) {
                } else out.append(ch);
                break;
            case 1:
                state = c == '[' ? 2 : (c == ']' || c == 'P' || c == '_' || c == '^') ? 3 : 0;
                break;
            case 2:
                if (c >= 0x40 && c <= 0x7e) state = 0;
                break;
            case 3:
                if (c == 0x07) state = 0;
                else if (c == 0x1b) state = 4;
                break;
            case 4:
                state = c == '\\' ? 0 : 3;
                break;
            default: state = 0;
        }
    }
    return QString::fromUtf8(out);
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
    if (a.regex && !a.expect.empty()) {
        m_regex = QRegularExpression(QString::fromStdString(a.expect));
        m_regex.optimize();
    }
    m_status = a.expect.empty() ? tr("Logon action %1 of %2: sending").arg(m_step + 1).arg(steps())
                                : tr("Logon action %1 of %2: waiting for \"%3\"").arg(m_step + 1).arg(steps()).arg(shortened(a.expect));
    emit changed();
    m_timer.start(a.timeoutMs);
    tryMatch();
}

void LogonRunner::feed(const QByteArray& bytes) {
    if (m_state != State::Running) return;
    m_window += plainText(bytes, m_escape);
    if (m_window.size() > kWindowLimit) m_window.remove(0, m_window.size() - kWindowLimit);
    tryMatch();
}

void LogonRunner::tryMatch() {
    while (m_state == State::Running && m_step < steps()) {
        const auto& a = m_actions[static_cast<std::size_t>(m_step)];
        qsizetype end = -1;
        if (a.expect.empty()) {
            end = 0;
        } else if (a.regex) {
            const auto m = m_regex.match(m_window);
            if (m.hasMatch()) end = m.capturedEnd();
        } else {
            const QString needle = QString::fromStdString(a.expect);
            const qsizetype at = m_window.indexOf(needle);
            if (at >= 0) end = at + needle.size();
        }
        if (end < 0) return;
        m_timer.stop();
        m_window.remove(0, end);  // the next step only sees output after this match
        QByteArray bytes;
        if (a.sendKind == st::sessions::LogonSendKind::SavedSecret) {
            if (m_secretGate && !m_secretGatePassed) {
                if (!m_secretGate()) {
                    complete(State::Failed, tr("Logon action %1 of %2 stopped: the saved secret was not sent over the unencrypted connection.")
                                                .arg(m_step + 1)
                                                .arg(steps()));
                    return;
                }
                m_secretGatePassed = true;
            }
            auto secret = m_secret ? m_secret() : std::nullopt;
            if (!secret) {
                complete(State::Failed, tr("Logon action %1 of %2 stopped: this session has no saved secret to send.").arg(m_step + 1).arg(steps()));
                return;
            }
            bytes = QByteArray(secret->view().data(), static_cast<qsizetype>(secret->size()));
        } else {
            bytes = QByteArray::fromStdString(a.sendText);
        }
        if (a.appendEnter) bytes.append('\r');
        ST_INFO("logon", "logon action {} of {} matched; sending {}", m_step + 1, steps(),
                a.sendKind == st::sessions::LogonSendKind::SavedSecret ? "the saved secret" : "text");
        emit sendRequested(bytes);
        bytes.fill('\0');
        ++m_step;
        beginStep();
        return;  // beginStep() matched the next step against what is left, if anything
    }
}

void LogonRunner::cancel() {
    if (m_state != State::Running) return;
    complete(State::Cancelled, tr("Logon actions cancelled at step %1 of %2.").arg(m_step + 1).arg(steps()));
}

void LogonRunner::complete(State state, const QString& message) {
    m_timer.stop();
    m_state = state;
    m_status = message;
    m_window.clear();
    ST_INFO("logon", "logon actions ended: {}", message.toStdString());
    emit changed();
    emit finished(state, message);
}

}  // namespace st::ui
