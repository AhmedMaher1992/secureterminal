#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <atomic>
#include <condition_variable>
#include <map>
#include <mutex>
#include <optional>
#include <vector>

#include "security/SecureString.h"
#include "ssh/SshInteraction.h"

namespace st::ssh {

/// Bridges SshInteraction (called on an SSH worker thread, blocking) to GUI-thread signals and answer*() calls.
/// Used by SshTransport (terminal) and by the SFTP connection, so both ask the user with exactly the same prompts.
///
/// The object lives on the GUI thread. Requests are posted to it as queued calls; the worker waits for the matching
/// answer*() or for its stop token. Optional preset secrets (from the credential store) are consumed by the first
/// matching request, so a saved password is used once and never kept.
class QtInteraction final : public QObject, public SshInteraction {
    Q_OBJECT
public:
    explicit QtInteraction(QObject* parent = nullptr) : QObject(parent) {}

    void setCredentials(st::security::SecureString password, st::security::SecureString passphrase);
    // Secrets for one hop of a jump chain (0-based), consumed by the first matching request of that hop.
    void setHopCredentials(std::size_t hopIndex, st::security::SecureString password, st::security::SecureString passphrase);
    std::optional<st::security::SecureString> hopPassword(const JumpHop& hop, std::size_t hopIndex, PasswordReason reason,
                                                          std::stop_token stop) override;
    std::optional<st::security::SecureString> hopPassphrase(const JumpHop& hop, std::size_t hopIndex, const std::string& keyPath,
                                                            std::stop_token stop) override;

    HostKeyDecision confirmHostKey(const HostKeyPrompt& prompt, std::stop_token stop) override;
    std::optional<st::security::SecureString> password(const std::string& user, const std::string& host, PasswordReason reason,
                                                       std::stop_token stop) override;
    std::optional<st::security::SecureString> passphrase(const std::string& keyPath, std::stop_token stop) override;
    std::optional<std::vector<st::security::SecureString>> keyboardInteractive(const KeyboardInteractiveRequest& request,
                                                                               std::stop_token stop) override;

    // Thread-safe; ids come from the request signals.
    void answerHostKey(quint64 id, HostKeyDecision decision);
    void answerSecret(quint64 id, std::optional<st::security::SecureString> secret);
    void answerKeyboardInteractive(quint64 id, std::optional<std::vector<st::security::SecureString>> answers);

signals:
    void hostKeyDecisionRequested(quint64 id, const st::ssh::HostKeyPrompt& prompt);
    void passwordRequested(quint64 id, const QString& user, const QString& host, bool retry);
    void passphraseRequested(quint64 id, const QString& keyPath);
    void keyboardInteractiveRequested(quint64 id, const QString& name, const QString& instruction, const QStringList& prompts,
                                      const QList<bool>& echo);

private:
    struct Answer {
        HostKeyDecision decision = HostKeyDecision::Reject;
        std::optional<st::security::SecureString> secret;
        std::optional<std::vector<st::security::SecureString>> answers;
    };
    void deliver(quint64 id, Answer answer);
    std::optional<Answer> wait(quint64 id, std::stop_token stop);

    std::mutex m_mutex;
    std::condition_variable_any m_cv;
    std::map<quint64, Answer> m_answers;
    std::atomic<quint64> m_next{1};
    std::optional<st::security::SecureString> m_presetPassword;
    std::optional<st::security::SecureString> m_presetPassphrase;
    std::map<std::size_t, std::pair<st::security::SecureString, st::security::SecureString>> m_hopPresets;
};

}  // namespace st::ssh

Q_DECLARE_METATYPE(st::ssh::HostKeyPrompt)
