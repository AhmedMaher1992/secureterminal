#include "ui/ForwardingController.h"

#include <utility>

#include <QDir>
#include <QTimer>

#include "app/AppPaths.h"
#include "common/Logger.h"
#include "sessions/SessionLauncher.h"
#include "sessions/SessionManager.h"
#include "ui/ForwardingView.h"
#include "ui/Question.h"
#include "ui/ReconnectScheduler.h"
#include "ui/SshDialogs.h"

namespace st::ui {

namespace {
constexpr const char* kLog = "forward";
QString q(const std::string& s) { return QString::fromUtf8(s.data(), static_cast<qsizetype>(s.size())); }
}  // namespace

ForwardingController::ForwardingController(QObject* parent) : QObject(parent) {
    connect(&LockWatch::instance(), &LockWatch::changed, this, &ForwardingController::retryHeld);
}

ForwardingController::~ForwardingController() { shutdown(); }

ForwardingController::Active* ForwardingController::find(const QString& sessionId) {
    for (auto& a : m_active) {
        if (a->sessionId == sessionId) return a.get();
    }
    return nullptr;
}

ForwardingView* ForwardingController::view(const QString& sessionId) const {
    for (const auto& a : m_active) {
        if (a->sessionId == sessionId) return a->view;
    }
    return nullptr;
}

st::forwarding::ForwardingConnection* ForwardingController::connection(const QString& sessionId) const {
    for (const auto& a : m_active) {
        if (a->sessionId == sessionId) return a->connection.get();
    }
    return nullptr;
}

bool ForwardingController::openForSaved(const QString& sessionId) {
    if (m_shuttingDown) return false;
    if (m_manager == nullptr) {
        emit errorOccurred(tr("Saved sessions are not available (the session database could not be opened)."));
        return false;
    }
    if (find(sessionId) != nullptr) {
        emit opened(sessionId, find(sessionId)->view, find(sessionId)->title);  // focus the existing tab
        return true;
    }
    auto session = m_manager->getSession(sessionId.toStdString());
    if (!session.ok()) {
        emit errorOccurred(tr("Cannot open forwarding: %1").arg(q(session.error().message)));
        return false;
    }
    if (session.value().protocol != st::sessions::Protocol::Ssh) {
        emit errorOccurred(tr("Port forwarding is only available for SSH sessions."));
        return false;
    }
    auto a = std::make_unique<Active>();
    a->sessionId = sessionId;
    a->title = q(session.value().name);
    a->autostart = session.value().ssh.forwardingAutostart;
    a->view = new ForwardingView();
    a->view->model()->setRules(session.value().ssh.forwards);
    ForwardingView* v = a->view;

    connect(v, &ForwardingView::connectRequested, this, [this, sessionId] {
        if (Active* a = find(sessionId); a != nullptr && (!a->connection || a->connection->isFinished())) connectActive(*a);
    });
    connect(v, &ForwardingView::disconnectRequested, this, [this, sessionId] {
        if (Active* a = find(sessionId); a != nullptr && a->connection) a->connection->close();
    });
    connect(v, &ForwardingView::startRequested, this, [this, sessionId](const QStringList& ids) {
        if (Active* a = find(sessionId); a != nullptr && a->connection) {
            for (const QString& id : ids) a->connection->startRule(id);
        }
    });
    connect(v, &ForwardingView::stopRequested, this, [this, sessionId](const QStringList& ids) {
        if (Active* a = find(sessionId); a != nullptr && a->connection) {
            for (const QString& id : ids) a->connection->stopRule(id);
        }
    });
    connect(v, &ForwardingView::startAllRequested, this, [this, sessionId] {
        if (Active* a = find(sessionId); a != nullptr && a->connection) a->connection->startAll();
    });
    connect(v, &ForwardingView::stopAllRequested, this, [this, sessionId] {
        if (Active* a = find(sessionId); a != nullptr && a->connection) a->connection->stopAll();
    });
    connect(v, &ForwardingView::ruleAdded, this, [this, sessionId](const st::forwarding::ForwardRule& rule) {
        Active* a = find(sessionId);
        if (a == nullptr) return;
        auto rules = a->view->model()->rules();
        rules.push_back(rule);
        if (saveRules(*a, rules) && a->connection && !a->connection->isFinished()) {
            if (const auto problem = a->connection->addRule(rule)) emit errorOccurred(q(*problem));
        }
    });
    connect(v, &ForwardingView::ruleEdited, this, [this, sessionId](const st::forwarding::ForwardRule& rule) {
        Active* a = find(sessionId);
        if (a == nullptr) return;
        auto rules = a->view->model()->rules();
        for (auto& r : rules) {
            if (r.id == rule.id) r = rule;
        }
        if (saveRules(*a, rules) && a->connection && !a->connection->isFinished()) {
            // The running rule is replaced: stop and forget it, then add the edited definition (stopped).
            (void)a->connection->removeRule(q(rule.id));
            if (const auto problem = a->connection->addRule(rule)) emit errorOccurred(q(*problem));
        }
    });
    connect(v, &ForwardingView::ruleDeleted, this, [this, sessionId](const QString& id) {
        Active* a = find(sessionId);
        if (a == nullptr) return;
        auto rules = a->view->model()->rules();
        rules.erase(std::remove_if(rules.begin(), rules.end(), [&](const auto& r) { return q(r.id) == id; }), rules.end());
        if (saveRules(*a, rules) && a->connection && !a->connection->isFinished()) (void)a->connection->removeRule(id);
    });

    Active& ref = *a;
    m_active.push_back(std::move(a));
    emit opened(sessionId, v, ref.title);
    return connectActive(ref);
}

ReconnectScheduler* ForwardingController::reconnectScheduler(const QString& sessionId) const {
    for (const auto& a : m_active) {
        if (a->sessionId == sessionId) return a->reconnect.get();
    }
    return nullptr;
}

void ForwardingController::onConnectionFinished(const QString& sessionId, const st::forwarding::ForwardingConnection* connection,
                                                const st::ssh::SshError& error) {
    Active* a = find(sessionId);
    if (a == nullptr || a->connection.get() != connection || m_shuttingDown || m_manager == nullptr) return;
    if (a->held) return;  // retryHeld() makes the next attempt; what was listening before stays remembered
    auto session = m_manager->getSession(sessionId.toStdString());
    if (!session.ok() || session.value().ssh.reconnectMode == st::ssh::ReconnectMode::Off) {
        if (a->reconnect) {
            a->reconnect.reset();
            if (a->view) a->view->setReconnectScheduler(nullptr);
        }
        return;
    }
    // Remember what was listening, so a successful reconnect restores exactly that (never more).
    a->resumeRules = a->listening;
    st::ssh::ReconnectSettings settings = m_reconnectTiming;
    settings.mode = session.value().ssh.reconnectMode;
    settings.maxAttempts = session.value().ssh.reconnectMaxAttempts;
    if (!a->reconnect) {
        a->reconnect = std::make_unique<ReconnectScheduler>(settings, nullptr, m_reconnectSeed);
        connect(a->reconnect.get(), &ReconnectScheduler::attemptRequested, this, [this, sessionId] {
            if (Active* x = find(sessionId); x != nullptr && !m_shuttingDown) connectActive(*x);
        });
        connect(a->reconnect.get(), &ReconnectScheduler::cancelled, this, [this, sessionId] {
            if (Active* x = find(sessionId); x != nullptr) {
                x->resumeRules.clear();
                if (x->connection && !x->connection->isFinished()) x->connection->abort();
            }
        });
        if (a->view) a->view->setReconnectScheduler(a->reconnect.get());
    } else if (a->reconnect->settings().mode != settings.mode || a->reconnect->maxAttempts() != settings.maxAttempts) {
        a->reconnect->setSettings(settings);
    }
    const st::ssh::ConnectionEnd end = error ? st::ssh::ConnectionEnd{st::ssh::EndCause::Failure, error.kind}
                                             : st::ssh::ConnectionEnd{st::ssh::EndCause::LocalRequest, st::ssh::SshErrorKind::None};
    if (end.cause == st::ssh::EndCause::LocalRequest) a->resumeRules.clear();
    a->listening.clear();  // the next connection reports its own listeners
    a->reconnect->connectionEnded(end, q(error.message));
}

// docs/security/locking.md, "Questions": the attempt ends without an answer and is made again when the window is unlocked.
void ForwardingController::holdQuestion(const QString& sessionId) {
    Active* a = find(sessionId);
    if (a == nullptr || m_shuttingDown || !a->connection) return;
    ST_INFO(kLog, "a forwarding connection needs an answer while its window is locked: the attempt ends, nothing was accepted or sent");
    a->held = true;
    a->connection->abort();
    QTimer::singleShot(0, this, &ForwardingController::retryHeld);
}

void ForwardingController::retryHeld() {
    for (std::size_t i = 0; i < m_active.size(); ++i) {
        Active& a = *m_active[i];
        if (!a.held || m_shuttingDown || LockWatch::instance().covers(a.view)) continue;
        a.held = false;
        (void)connectActive(a);
    }
}

bool ForwardingController::saveRules(Active& a, const std::vector<st::forwarding::ForwardRule>& rules) {
    auto session = m_manager->getSession(a.sessionId.toStdString());
    if (!session.ok()) {
        emit errorOccurred(tr("The saved session is no longer available: %1").arg(q(session.error().message)));
        return false;
    }
    session.value().ssh.forwards = rules;
    auto saved = m_manager->updateSession(session.value());
    if (!saved.ok()) {
        emit errorOccurred(tr("The rule could not be saved: %1").arg(q(saved.error().message)));
        return false;
    }
    a.view->model()->setRules(saved.value().ssh.forwards);  // what was actually stored
    return true;
}

bool ForwardingController::connectActive(Active& a) {
    st::sessions::SessionLauncher launcher(*m_manager, st::shell::systemDiscoveryEnvironment());
    auto prepared = launcher.prepare(a.sessionId.toStdString());
    if (!prepared.ok()) {
        emit errorOccurred(q(prepared.error().message));
        a.view->setConnectionText(q(prepared.error().message), false);
        return false;
    }
    st::sessions::LaunchPlan plan = std::move(prepared).value();
    if (!plan.ssh) {
        emit errorOccurred(tr("Port forwarding is only available for SSH sessions."));
        return false;
    }
    std::shared_ptr<st::security::HostKeyStore> store = m_hostKeys ? m_hostKeys() : nullptr;
    if (!store) {
        if (!m_ownedStore) {
            m_ownedStore = std::make_shared<st::security::KnownHostsFile>(
                QDir(st::app::AppPaths::resolve().dataDir).filePath(QStringLiteral("known_hosts")).toStdString());
        }
        store = m_ownedStore;
    }
    auto connection = std::make_unique<st::forwarding::ForwardingConnection>(*plan.ssh, std::move(store));
    connection->setCredentials(std::move(plan.password), std::move(plan.passphrase));
    for (std::size_t i = 0; i < plan.hopPasswords.size(); ++i) {
        connection->setHopCredentials(i, std::move(plan.hopPasswords[i]), std::move(plan.hopPassphrases[i]));
    }
    new SshPromptHandler(connection->interaction(), connection.get(), windowOf(a.view, m_dialogParent), [this, id = a.sessionId] { holdQuestion(id); });
    for (const auto& rule : a.view->model()->rules()) {
        if (const auto problem = connection->addRule(rule)) {
            ST_WARN(kLog, "rule '{}' not loaded: {}", rule.name, *problem);
        }
    }
    a.view->model()->clearStatuses();
    ForwardingView* view = a.view;
    const QString id = a.sessionId;
    auto* raw = connection.get();
    connect(raw, &st::forwarding::ForwardingConnection::stateChanged, this, [this, id](st::forwarding::ServiceState s) {
        Active* a = find(id);
        if (a == nullptr || !a->view) return;
        const bool ready = s == st::forwarding::ServiceState::Ready;
        a->view->setConnectionText(QString::fromLatin1(st::forwarding::toString(s)), ready);
        if (ready) {
            // A listener only starts here when the user opted in for this session, or when it was listening before an
            // automatic reconnect.
            if (a->autostart) {
                for (const auto& r : a->view->model()->rules()) {
                    if (r.enabled) (void)a->connection->startRule(q(r.id));
                }
            }
            for (const QString& rid : std::exchange(a->resumeRules, {})) {
                (void)a->connection->startRule(rid);
            }
            if (a->reconnect) a->reconnect->connected();
        }
    });
    connect(raw, &st::forwarding::ForwardingConnection::notice, this, [view](const QString& text) {
        if (view) view->setConnectionText(text, false);
    });
    connect(raw, &st::forwarding::ForwardingConnection::ruleStatusChanged, view,
            [view](const QString& rid, const st::forwarding::ForwardStatus& st) { view->model()->setStatus(rid, st); });
    connect(raw, &st::forwarding::ForwardingConnection::ruleStatusChanged, this,
            [this, id, raw](const QString& rid, const st::forwarding::ForwardStatus& st) {
                Active* a = find(id);
                if (a == nullptr || a->connection.get() != raw) return;
                using st::forwarding::ForwardState;
                if (st.state == ForwardState::Active && !a->listening.contains(rid)) a->listening << rid;
                if (st.state == ForwardState::Stopped || st.state == ForwardState::Disabled) a->listening.removeAll(rid);
            });
    connect(raw, &st::forwarding::ForwardingConnection::finished, this, [this, id, raw](const st::ssh::SshError& e) {
        Active* a = find(id);
        if (a == nullptr || !a->view) return;
        a->view->setConnectionText(e ? tr("Disconnected: %1").arg(q(e.message)) : tr("Disconnected"), false);
        if (e) emit errorOccurred(q(e.message));
        onConnectionFinished(id, raw, e);
    });
    if (a.connection) retire(std::move(a.connection), false);
    a.connection = std::move(connection);
    a.view->setConnectionText(tr("Connecting..."), false);
    a.connection->open();
    ST_INFO(kLog, "forwarding connection for session {} opened", a.sessionId.toStdString());
    return true;
}

void ForwardingController::retire(std::unique_ptr<st::forwarding::ForwardingConnection> connection, bool graceful) {
    if (!connection) return;
    if (connection->isFinished() || !graceful) {
        connection->abort();
        connection.reset();  // joins the worker; it was told to stop, so this is prompt
        return;
    }
    auto* raw = connection.get();
    m_closing.push_back(std::move(connection));
    connect(raw, &st::forwarding::ForwardingConnection::finished, this, [this, raw] {
        QTimer::singleShot(0, this, [this, raw] {
            std::erase_if(m_closing, [raw](const auto& c) { return c.get() == raw; });
        });
    });
    raw->close();
}

void ForwardingController::close(const QString& sessionId) {
    const auto it = std::find_if(m_active.begin(), m_active.end(), [&](const auto& a) { return a->sessionId == sessionId; });
    if (it == m_active.end()) return;
    std::unique_ptr<Active> a = std::move(*it);
    m_active.erase(it);
    retire(std::move(a->connection), true);
    emit closed(sessionId);
    delete a->view.data();
}

void ForwardingController::shutdown() {
    m_shuttingDown = true;
    for (auto& a : m_active) {
        if (a->view) a->view->setReconnectScheduler(nullptr);
        a->reconnect.reset();
    }
    for (auto& a : m_active) {
        if (a->connection) a->connection->abort();
    }
    for (auto& c : m_closing) c->abort();
    m_closing.clear();
    for (auto& a : m_active) a->connection.reset();
}

}  // namespace st::ui
