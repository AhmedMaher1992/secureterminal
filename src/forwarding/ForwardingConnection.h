#pragma once

#include <QObject>
#include <QString>
#include <QTimer>
#include <memory>

#include "forwarding/ForwardingService.h"
#include "ssh/QtInteraction.h"

Q_DECLARE_METATYPE(st::forwarding::ServiceState)
Q_DECLARE_METATYPE(st::forwarding::ForwardStatus)
Q_DECLARE_METATYPE(st::ssh::SshError)

namespace st::forwarding {

/// GUI-thread facade over a ForwardingService: worker callbacks become queued signals, secrets and prompts go through
/// the same QtInteraction as the terminal and SFTP. Single use (a restart creates a new connection object).
class ForwardingConnection : public QObject {
    Q_OBJECT
public:
    ForwardingConnection(st::ssh::SshSessionConfig config, std::shared_ptr<st::security::HostKeyStore> hostKeys,
                         ForwardLimits limits = {}, QObject* parent = nullptr);
    ~ForwardingConnection() override;

    [[nodiscard]] st::ssh::QtInteraction* interaction() const noexcept { return m_interaction.get(); }
    void setCredentials(st::security::SecureString password, st::security::SecureString passphrase);
    void setHopCredentials(std::size_t hopIndex, st::security::SecureString password, st::security::SecureString passphrase);

    void open();
    /// Graceful (stops every rule, cancels remote forwards); falls back to abort() after 3 s.
    void close();
    void abort();
    bool waitForStopped(int milliseconds);
    [[nodiscard]] bool isFinished() const noexcept { return m_finished; }
    [[nodiscard]] ServiceState state() const noexcept { return m_state; }
    [[nodiscard]] const st::ssh::SshError& lastError() const noexcept { return m_lastError; }
    [[nodiscard]] const st::ssh::SshSessionConfig& config() const noexcept { return m_config; }

    // Rules (see ForwardingService). All non-blocking.
    [[nodiscard]] std::optional<std::string> addRule(const ForwardRule& rule);
    bool startRule(const QString& id);
    bool stopRule(const QString& id);
    bool removeRule(const QString& id);
    void startAll();
    void stopAll();
    [[nodiscard]] std::vector<ForwardRule> rules() const;
    [[nodiscard]] std::optional<ForwardStatus> status(const QString& id) const;
    [[nodiscard]] ForwardingService* service() const noexcept { return m_service.get(); }

signals:
    void stateChanged(st::forwarding::ServiceState state);
    void sshStateChanged(st::ssh::SshState state);
    void notice(const QString& text);
    void ruleStatusChanged(const QString& ruleId, const st::forwarding::ForwardStatus& status);
    void finished(const st::ssh::SshError& error);

private:
    template <class Fn>
    void post(Fn&& fn);

    st::ssh::SshSessionConfig m_config;
    std::shared_ptr<st::security::HostKeyStore> m_hostKeys;
    std::shared_ptr<st::ssh::QtInteraction> m_interaction;
    ForwardLimits m_limits;
    std::unique_ptr<ForwardingService> m_service;
    QTimer m_closeTimer;
    ServiceState m_state = ServiceState::Created;
    st::ssh::SshError m_lastError;
    bool m_opened = false;
    bool m_finished = false;
};

}  // namespace st::forwarding
