#pragma once

#include <QObject>
#include <QPointer>
#include <QString>
#include <functional>
#include <map>
#include <memory>

#include "forwarding/ForwardingConnection.h"

class QWidget;

namespace st::sessions {
class SessionManager;
}

namespace st::ui {

class ForwardingView;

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
    void setDialogParent(QWidget* parent) noexcept { m_dialogParent = parent; }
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
    };
    bool connectActive(Active& a);
    Active* find(const QString& sessionId);
    bool saveRules(Active& a, const std::vector<st::forwarding::ForwardRule>& rules);
    void retire(std::unique_ptr<st::forwarding::ForwardingConnection> connection, bool graceful);

    st::sessions::SessionManager* m_manager = nullptr;
    QWidget* m_dialogParent = nullptr;
    std::function<std::shared_ptr<st::security::HostKeyStore>()> m_hostKeys;
    std::shared_ptr<st::security::HostKeyStore> m_ownedStore;
    std::vector<std::unique_ptr<Active>> m_active;
    std::vector<std::unique_ptr<st::forwarding::ForwardingConnection>> m_closing;
    bool m_shuttingDown = false;
};

}  // namespace st::ui
