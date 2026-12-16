#pragma once

#include <QObject>
#include <QPointer>
#include <QString>
#include <functional>
#include <map>
#include <memory>
#include <optional>

#include "forwarding/ForwardingConnection.h"
#include "ssh/Reconnect.h"
#include "ui/DialogParent.h"

class QWidget;

namespace st::sessions {
class SessionManager;
}

namespace st::ui {

class ForwardingView;
class ReconnectScheduler;

/// Application service for forwarding: one ForwardingConnection (one SSH connection through the session's jump chain)
/// per saved SSH session. It loads and saves the session's rules, mirrors them into the running service and keeps the
/// view informed. It never starts a listener on its own unless the session explicitly enables "start forwarding on
/// connect". The workspace and the terminal know nothing about it.
class ForwardingController final : public QObject {
    Q_OBJECT
public:
    explicit ForwardingController(QObject* parent = nullptr);
    ~ForwardingController() override;

    void setSessionManager(st::sessions::SessionManager* manager) noexcept { m_manager = manager; }
    void setDialogParent(DialogParent parent) { m_dialogParent = std::move(parent); }
    void setHostKeyProvider(std::function<std::shared_ptr<st::security::HostKeyStore>()> provider) { m_hostKeys = std::move(provider); }

    /// Opens (or focuses) the forwarding tab of a saved SSH session and connects. Rules start only on request, or
    /// automatically when the session has "start forwarding on connect" enabled.
    bool openForSaved(const QString& sessionId);
    void close(const QString& sessionId);
    /// Immediate: stops every connection without waiting for the network. Used on application exit.
    void shutdown();

    [[nodiscard]] int count() const noexcept { return static_cast<int>(m_active.size()); }
    [[nodiscard]] ForwardingView* view(const QString& sessionId) const;
    [[nodiscard]] st::forwarding::ForwardingConnection* connection(const QString& sessionId) const;
    /// Automatic reconnect state of a session's forwarding connection (reconnect mode not Off), else nullptr.
    [[nodiscard]] ReconnectScheduler* reconnectScheduler(const QString& sessionId) const;
    void setReconnectSeed(std::optional<std::uint64_t> seed) noexcept { m_reconnectSeed = seed; }
    /// Timing (delays, factor, jitter) of reconnects; mode and attempt cap always come from the saved session.
    void setReconnectTiming(const st::ssh::ReconnectSettings& timing) noexcept { m_reconnectTiming = timing; }

signals:
    void opened(const QString& sessionId, st::ui::ForwardingView* view, const QString& title);
    void closed(const QString& sessionId);
    void errorOccurred(const QString& message);

private:
    struct Active {
        QString sessionId;
        QString title;
        QPointer<ForwardingView> view;
        std::unique_ptr<st::forwarding::ForwardingConnection> connection;
        bool autostart = false;
        std::unique_ptr<ReconnectScheduler> reconnect;
        bool held = false;        // a lock kept its question back: connects again after unlocking
        QStringList listening;    // rules that reached Active and were not stopped by the user since
        QStringList resumeRules;  // `listening` when the connection was lost; restarted after a reconnect
    };
    bool connectActive(Active& a);
    void holdQuestion(const QString& sessionId);
    void retryHeld();
    void onConnectionFinished(const QString& sessionId, const st::forwarding::ForwardingConnection* connection,
                              const st::ssh::SshError& error);
    Active* find(const QString& sessionId);
    bool saveRules(Active& a, const std::vector<st::forwarding::ForwardRule>& rules);
    void retire(std::unique_ptr<st::forwarding::ForwardingConnection> connection, bool graceful);

    st::sessions::SessionManager* m_manager = nullptr;
    DialogParent m_dialogParent;
    std::function<std::shared_ptr<st::security::HostKeyStore>()> m_hostKeys;
    std::shared_ptr<st::security::HostKeyStore> m_ownedStore;
    std::vector<std::unique_ptr<Active>> m_active;
    std::vector<std::unique_ptr<st::forwarding::ForwardingConnection>> m_closing;
    bool m_shuttingDown = false;
    std::optional<std::uint64_t> m_reconnectSeed;
    st::ssh::ReconnectSettings m_reconnectTiming;
};

}  // namespace st::ui
