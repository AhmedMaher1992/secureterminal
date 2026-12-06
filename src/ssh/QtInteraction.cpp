#include "ssh/QtInteraction.h"

#include <QMetaObject>

namespace st::ssh {

namespace {
QString q(const std::string& s) { return QString::fromUtf8(s.data(), static_cast<qsizetype>(s.size())); }
}  // namespace

void QtInteraction::setCredentials(st::security::SecureString password, st::security::SecureString passphrase) {
    std::lock_guard lock(m_mutex);
    m_presetPassword = std::move(password);
    m_presetPassphrase = std::move(passphrase);
}

void QtInteraction::setHopCredentials(std::size_t hopIndex, st::security::SecureString password, st::security::SecureString passphrase) {
    std::lock_guard lock(m_mutex);
    m_hopPresets[hopIndex] = {std::move(password), std::move(passphrase)};
}

std::optional<st::security::SecureString> QtInteraction::hopPassword(const JumpHop& hop, std::size_t hopIndex, PasswordReason reason,
                                                                    std::stop_token stop) {
    if (reason == PasswordReason::First) {
        std::lock_guard lock(m_mutex);
        if (const auto it = m_hopPresets.find(hopIndex); it != m_hopPresets.end() && !it->second.first.empty()) {
            auto taken = std::move(it->second.first);
            it->second.first = {};
            return taken;
        }
    }
    return password(hop.username, hop.host, reason, stop);  // asks the user, naming the hop's user and host
}

std::optional<st::security::SecureString> QtInteraction::hopPassphrase(const JumpHop&, std::size_t hopIndex, const std::string& keyPath,
                                                                      std::stop_token stop) {
    {
        std::lock_guard lock(m_mutex);
        if (const auto it = m_hopPresets.find(hopIndex); it != m_hopPresets.end() && !it->second.second.empty()) {
            auto taken = std::move(it->second.second);
            it->second.second = {};
            return taken;
        }
    }
    return passphrase(keyPath, stop);
}

HostKeyDecision QtInteraction::confirmHostKey(const HostKeyPrompt& prompt, std::stop_token stop) {
    const quint64 id = m_next.fetch_add(1);
    QMetaObject::invokeMethod(this, [=, this] { emit hostKeyDecisionRequested(id, prompt); }, Qt::QueuedConnection);
    auto answer = wait(id, stop);
    return answer ? answer->decision : HostKeyDecision::Reject;
}

std::optional<st::security::SecureString> QtInteraction::password(const std::string& user, const std::string& host,
                                                                  PasswordReason reason, std::stop_token stop) {
    if (reason == PasswordReason::First) {
        std::lock_guard lock(m_mutex);
        if (m_presetPassword && !m_presetPassword->empty()) {
            auto taken = std::move(*m_presetPassword);
            m_presetPassword.reset();
            return taken;
        }
    }
    const quint64 id = m_next.fetch_add(1);
    const QString u = q(user), h = q(host);
    const bool retry = reason == PasswordReason::Retry;
    QMetaObject::invokeMethod(this, [=, this] { emit passwordRequested(id, u, h, retry); }, Qt::QueuedConnection);
    auto answer = wait(id, stop);
    return answer ? std::move(answer->secret) : std::nullopt;
}

std::optional<st::security::SecureString> QtInteraction::passphrase(const std::string& keyPath, std::stop_token stop) {
    {
        std::lock_guard lock(m_mutex);
        if (m_presetPassphrase && !m_presetPassphrase->empty()) {
            auto taken = std::move(*m_presetPassphrase);
            m_presetPassphrase.reset();
            return taken;
        }
    }
    const quint64 id = m_next.fetch_add(1);
    const QString path = q(keyPath);
    QMetaObject::invokeMethod(this, [=, this] { emit passphraseRequested(id, path); }, Qt::QueuedConnection);
    auto answer = wait(id, stop);
    return answer ? std::move(answer->secret) : std::nullopt;
}

std::optional<std::vector<st::security::SecureString>> QtInteraction::keyboardInteractive(const KeyboardInteractiveRequest& request,
                                                                                          std::stop_token stop) {
    const quint64 id = m_next.fetch_add(1);
    QStringList prompts;
    QList<bool> echo;
    for (const auto& p : request.prompts) {
        prompts << q(p.text);
        echo << p.echo;
    }
    const QString name = q(request.name), instruction = q(request.instruction);
    QMetaObject::invokeMethod(this, [=, this] { emit keyboardInteractiveRequested(id, name, instruction, prompts, echo); },
                              Qt::QueuedConnection);
    auto answer = wait(id, stop);
    return answer ? std::move(answer->answers) : std::nullopt;
}

void QtInteraction::answerHostKey(quint64 id, HostKeyDecision decision) {
    Answer a;
    a.decision = decision;
    deliver(id, std::move(a));
}

void QtInteraction::answerSecret(quint64 id, std::optional<st::security::SecureString> secret) {
    Answer a;
    a.secret = std::move(secret);
    deliver(id, std::move(a));
}

void QtInteraction::answerKeyboardInteractive(quint64 id, std::optional<std::vector<st::security::SecureString>> answers) {
    Answer a;
    a.answers = std::move(answers);
    deliver(id, std::move(a));
}

void QtInteraction::deliver(quint64 id, Answer answer) {
    {
        std::lock_guard lock(m_mutex);
        m_answers.insert_or_assign(id, std::move(answer));
    }
    m_cv.notify_all();
}

std::optional<QtInteraction::Answer> QtInteraction::wait(quint64 id, std::stop_token stop) {
    std::unique_lock lock(m_mutex);
    if (!m_cv.wait(lock, stop, [&] { return m_answers.contains(id); })) {
        return std::nullopt;
    }
    Answer a = std::move(m_answers.at(id));
    m_answers.erase(id);
    return a;
}

}  // namespace st::ssh
