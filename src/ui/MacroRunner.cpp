#include "ui/MacroRunner.h"
#include "ui/SecretBytes.h"

#include <QPointer>

#include "common/Logger.h"
#include "terminal/core/Input.h"
#include "ui/LogonRunner.h"

namespace st::ui {

using st::sessions::MacroStep;
using st::sessions::MacroStepKind;

namespace {
QString shortened(const std::string& s) {
    QString t = QString::fromStdString(s);
    return t.size() > 40 ? t.left(37) + QStringLiteral("...") : t;
}
}  // namespace

MacroRunner::MacroRunner(st::sessions::Macro macro, Sink sink, QObject* parent)
    : QObject(parent), m_macro(std::move(macro)), m_sink(std::move(sink)) {
    m_timer.setSingleShot(true);
    connect(&m_timer, &QTimer::timeout, this, [this] {
        if (m_state != State::Running || m_step >= steps()) return;
        const MacroStep& s = m_macro.steps[static_cast<std::size_t>(m_step)];
        if (s.kind == MacroStepKind::Pause) {
            m_waiting = false;
            ++m_step;
            advance();
            return;
        }
        complete(State::TimedOut, prefix() + tr("stopped at step %1 of %2: \"%3\" did not appear within %4 s.")
                                                .arg(m_step + 1)
                                                .arg(steps())
                                                .arg(shortened(s.text))
                                                .arg(s.timeoutMs / 1000.0));
    });
}

QString MacroRunner::prefix() const { return tr("Macro \"%1\": ").arg(name()); }

std::optional<char> MacroRunner::controlByte(const std::string& keyName) {
    if (keyName.size() == 6 && keyName.rfind("Ctrl+", 0) == 0) {
        const char c = keyName[5];
        if (c >= 'A' && c <= 'Z') return static_cast<char>(c - 'A' + 1);
        if (c == '[') return '\x1b';
        if (c == '\\') return '\x1c';
        if (c == ']') return '\x1d';
    }
    return std::nullopt;
}

std::optional<st::term::KeyEvent> MacroRunner::keyEvent(const std::string& n) {
    using st::term::Key;
    static const std::pair<const char*, Key> named[] = {
        {"Enter", Key::Enter},   {"Tab", Key::Tab},         {"Escape", Key::Escape},     {"Backspace", Key::Backspace},
        {"Up", Key::Up},         {"Down", Key::Down},       {"Left", Key::Left},         {"Right", Key::Right},
        {"Home", Key::Home},     {"End", Key::End},         {"PageUp", Key::PageUp},     {"PageDown", Key::PageDown},
        {"Insert", Key::Insert}, {"Delete", Key::Delete},   {"F1", Key::F1},             {"F2", Key::F2},
        {"F3", Key::F3},         {"F4", Key::F4},           {"F5", Key::F5},             {"F6", Key::F6},
        {"F7", Key::F7},         {"F8", Key::F8},           {"F9", Key::F9},             {"F10", Key::F10},
        {"F11", Key::F11},       {"F12", Key::F12},
    };
    for (const auto& [text, key] : named) {
        if (n == text) {
            st::term::KeyEvent e;
            e.key = key;
            return e;
        }
    }
    return std::nullopt;
}

void MacroRunner::start() {
    if (m_state != State::Idle) return;
    if (m_macro.steps.empty()) {
        complete(State::Done, prefix() + tr("nothing to do."));
        return;
    }
    m_state = State::Running;
    m_step = 0;
    ST_INFO("macro", "running macro with {} step(s)", m_macro.steps.size());
    advance();
}

// With a queue the step ends when everything was sent, which is at once when there is no delay.
void MacroRunner::emitBytes(const QByteArray& bytes, bool secret) {
    if (!m_sink.queue) {
        if (m_sink.send) m_sink.send(bytes);
        return;
    }
    if (bytes.isEmpty()) return;
    m_sending = true;
    const QPointer<MacroRunner> self(this);
    m_sink.queue(this, bytes, secret, [self](bool complete, const QString& why) {
        if (!self) return;
        self->m_sending = false;
        if (self->m_state != State::Running) return;
        if (!complete) {
            self->complete(State::Failed, self->prefix() + tr("stopped while sending: %1.").arg(why));
            return;
        }
        self->advance();  // does nothing while advance() is what called
    });
}

void MacroRunner::advance() {
    if (m_advancing) return;  // a send that delivered output synchronously must not re-enter
    m_advancing = true;
    while (m_state == State::Running && !m_waiting && !m_asking && !m_sending) {
        if (m_step >= steps()) {
            complete(State::Done, prefix() + tr("finished (%1 steps).").arg(steps()));
            break;
        }
        const MacroStep& s = m_macro.steps[static_cast<std::size_t>(m_step)];
        const bool sends = s.kind == MacroStepKind::SendText || s.kind == MacroStepKind::SendKey || s.kind == MacroStepKind::SendCredential;
        if (sends && m_sink.blocked && m_sink.blocked()) {
            complete(State::Failed, prefix() + tr("stopped at step %1 of %2: a file transfer is running in this pane.").arg(m_step + 1).arg(steps()));
            break;
        }
        switch (s.kind) {
            case MacroStepKind::SendText: {
                QByteArray bytes = QByteArray::fromStdString(s.text);
                if (s.appendEnter) bytes.append('\r');
                ++m_step;
                emitBytes(bytes, false);
                break;
            }
            case MacroStepKind::SendKey:
                if (const auto c = controlByte(s.text)) {
                    emitBytes(QByteArray(1, *c), false);
                } else if (const auto e = keyEvent(s.text)) {
                    if (m_sink.queue && m_sink.encode) emitBytes(m_sink.encode(*e), false);
                    else if (m_sink.key) m_sink.key(*e);
                } else {
                    complete(State::Failed, prefix() + tr("step %1 names an unknown key.").arg(m_step + 1));
                    break;
                }
                ++m_step;
                break;
            case MacroStepKind::SendCredential: {
                // Validation guarantees it, checked again here: a secret only answers a prompt the macro waited for.
                if (m_step == 0 || m_macro.steps[static_cast<std::size_t>(m_step - 1)].kind != MacroStepKind::WaitFor) {
                    complete(State::Failed, prefix() + tr("stopped at step %1 of %2: a \"Send saved password\" step must directly follow a wait "
                                                          "step (the prompt it answers); nothing was sent.")
                                                           .arg(m_step + 1)
                                                           .arg(steps()));
                    break;
                }
                if (m_sink.secretGate && !m_secretGatePassed) {
                    askGate();
                    break;
                }
                auto secret = m_sink.secret ? m_sink.secret() : std::nullopt;
                if (!secret) {
                    complete(State::Failed, prefix() + tr("stopped at step %1 of %2: this pane's session has no saved secret to send.")
                                                           .arg(m_step + 1)
                                                           .arg(steps()));
                    break;
                }
                QByteArray bytes = secretBytes(*secret, s.appendEnter);
                secret.reset();  // wiped (SecureString): only `bytes` holds it now
                ST_INFO("macro", "macro step {} sends the saved secret", m_step + 1);
                ++m_step;
                emitBytes(bytes, true);
                wipeSent(bytes);  // in place, also if a receiver kept a shared reference
                break;
            }
            case MacroStepKind::WaitFor:
                m_waiting = true;
                m_status = prefix() + tr("step %1 of %2: waiting for \"%3\"").arg(m_step + 1).arg(steps()).arg(shortened(s.text));
                m_timer.start(s.timeoutMs);
                emit changed();
                m_matcher.setPattern(QString::fromStdString(s.text), s.regex);
                if (handle(m_matcher.search())) {
                    m_waiting = false;
                    ++m_step;
                }
                break;
            case MacroStepKind::Pause:
                m_waiting = true;
                m_status = prefix() + tr("step %1 of %2: pausing %3 s").arg(m_step + 1).arg(steps()).arg(s.timeoutMs / 1000.0);
                m_timer.start(s.timeoutMs);
                emit changed();
                break;
            case MacroStepKind::Stop:
                complete(State::Done, prefix() + tr("stopped by step %1 of %2.").arg(m_step + 1).arg(steps()));
                break;
        }
    }
    m_advancing = false;
}

// Never from advance() itself: it runs inside the connection's delivery of output, and the question runs an event loop in which
// the pane, and the connection with it, can go.
void MacroRunner::askGate() {
    m_asking = true;
    m_matcher.setPattern({}, false);  // the wait has matched: what arrives from now on belongs to the later ones
    QTimer::singleShot(0, this, [this] {
        if (m_state != State::Running) return;
        const QPointer<MacroRunner> self(this);
        const auto gate = m_sink.secretGate;
        const bool send = gate();
        if (!self) return;
        m_asking = false;
        if (m_state != State::Running) return;  // cancelled meanwhile, for example by a lock
        if (!send) {
            complete(State::Failed, prefix() + tr("stopped at step %1 of %2: the saved secret was not sent over the unencrypted connection.")
                                                   .arg(m_step + 1)
                                                   .arg(steps()));
            return;
        }
        m_secretGatePassed = true;
        advance();
    });
}

void MacroRunner::feed(const QByteArray& bytes) {
    if (m_state != State::Running) return;
    const bool waitStep = m_waiting && m_step < steps() && m_macro.steps[static_cast<std::size_t>(m_step)].kind == MacroStepKind::WaitFor;
    const auto result = m_matcher.feed(bytes);
    if (!waitStep) return;
    if (handle(result)) {
        m_waiting = false;
        ++m_step;
        advance();
    }
}

bool MacroRunner::handle(OutputMatcher::Result result) {
    switch (result) {
        case OutputMatcher::Result::Matched: m_timer.stop(); return true;
        case OutputMatcher::Result::NoMatch: return false;
        case OutputMatcher::Result::OverBudget: {
            const MacroStep& s = m_macro.steps[static_cast<std::size_t>(m_step)];
            complete(State::Failed, prefix() + tr("stopped at step %1 of %2: matching \"%3\" took more than %4 ms of every %5 ms of "
                                                  "output, too slow for this much output (a literal text or a simpler pattern keeps up).")
                                                   .arg(m_step + 1)
                                                   .arg(steps())
                                                   .arg(shortened(s.text))
                                                   .arg(OutputMatcher::kBudgetMs, 0, 'f', 0)
                                                   .arg(OutputMatcher::kBudgetWindowMs));
            return false;
        }
    }
    return false;
}

void MacroRunner::cancel(const QString& why) {
    if (m_state != State::Running) return;
    complete(State::Cancelled, why.isEmpty() ? prefix() + tr("cancelled at step %1 of %2.").arg(m_step + 1).arg(steps()) : prefix() + why);
}

void MacroRunner::complete(State state, const QString& message) {
    m_timer.stop();
    m_state = state;
    m_waiting = false;
    m_status = message;
    m_matcher.clear();
    ST_INFO("macro", "macro ended: {}", message.toStdString());
    emit changed();
    emit finished(state, message);
}

}  // namespace st::ui
