#include "forwarding/ForwardingConnection.h"

#include <QMetaObject>

#include "common/Logger.h"

namespace st::forwarding {

namespace {
constexpr const char* kLog = "forward";
constexpr int kGracefulCloseMs = 4000;
}  // namespace

ForwardingConnection::ForwardingConnection(st::ssh::SshSessionConfig config, std::shared_ptr<st::security::HostKeyStore> hostKeys,
                                           ForwardLimits limits, QObject* parent)
    : QObject(parent),
      m_config(std::move(config)),
      m_hostKeys(std::move(hostKeys)),
      m_interaction(std::make_shared<st::ssh::QtInteraction>()),
      m_limits(limits) {
    qRegisterMetaType<st::forwarding::ServiceState>();
    qRegisterMetaType<st::forwarding::ForwardStatus>();
    qRegisterMetaType<st::ssh::SshError>();
    qRegisterMetaType<st::ssh::SshState>();
    m_closeTimer.setSingleShot(true);
    m_closeTimer.setInterval(kGracefulCloseMs);
    connect(&m_closeTimer, &QTimer::timeout, this, [this] {
        if (!m_finished) {
            ST_WARN(kLog, "graceful forwarding close timed out; disconnecting immediately");
            abort();
        }
    });
    // The service exists from the start so rules can be added before the connection is open.
    ForwardingCallbacks cb;
    cb.onState = [this](ServiceState s) {
        post([this, s] {
            m_state = s;
            emit stateChanged(s);
        });
    };
    cb.onSshState = [this](st::ssh::SshState s) { post([this, s] { emit sshStateChanged(s); }); };
    cb.onNotice = [this](const std::string& t) {
        const QString text = QString::fromUtf8(t.data(), static_cast<qsizetype>(t.size()));
        post([this, text] { emit notice(text); });
    };
    cb.onRuleStatus = [this](const std::string& id, const ForwardStatus& st) {
        const QString qid = QString::fromStdString(id);
        post([this, qid, st] { emit ruleStatusChanged(qid, st); });
    };
    cb.onFinished = [this](const st::ssh::SshError& e) {
        post([this, e] {
            m_finished = true;
            m_lastError = e;
            m_closeTimer.stop();
            emit finished(e);
        });
    };
    m_service = std::make_unique<ForwardingService>(m_config, m_hostKeys, m_interaction, std::move(cb), m_limits);
}

ForwardingConnection::~ForwardingConnection() {
    // Joins the worker. Callbacks that fire during the join only post events to this object, which Qt discards.
    if (m_service) {
        m_service->requestDisconnect();
        m_service.reset();
    }
}

void ForwardingConnection::setCredentials(st::security::SecureString password, st::security::SecureString passphrase) {
    m_interaction->setCredentials(std::move(password), std::move(passphrase));
}

void ForwardingConnection::setHopCredentials(std::size_t hopIndex, st::security::SecureString password, st::security::SecureString passphrase) {
    m_interaction->setHopCredentials(hopIndex, std::move(password), std::move(passphrase));
}

template <class Fn>
void ForwardingConnection::post(Fn&& fn) {
    QMetaObject::invokeMethod(this, std::forward<Fn>(fn), Qt::QueuedConnection);
}

void ForwardingConnection::open() {
    if (m_opened) {
        return;
    }
    m_opened = true;
    if (auto problem = st::ssh::validate(m_config)) {
        m_lastError = st::ssh::SshError{st::ssh::SshErrorKind::InvalidConfiguration, *problem, {}};
        m_state = ServiceState::Failed;
        m_finished = true;
        post([this] {
            emit stateChanged(ServiceState::Failed);
            emit finished(m_lastError);
        });
        return;
    }
    ST_INFO(kLog, "opening forwarding connection to {}", st::ssh::displayName(m_config));
    m_service->start();
}

void ForwardingConnection::close() {
    if (!m_opened || m_finished) {
        return;
    }
    m_service->close();
    m_closeTimer.start();
}

void ForwardingConnection::abort() {
    if (m_service) {
        m_service->requestDisconnect();
    }
}

bool ForwardingConnection::waitForStopped(int milliseconds) {
    return !m_opened || m_finished || m_service->waitForFinished(std::chrono::milliseconds(milliseconds));
}

std::optional<std::string> ForwardingConnection::addRule(const ForwardRule& rule) { return m_service->addRule(rule); }
bool ForwardingConnection::startRule(const QString& id) { return m_service->startRule(id.toStdString()); }
bool ForwardingConnection::stopRule(const QString& id) { return m_service->stopRule(id.toStdString()); }
bool ForwardingConnection::removeRule(const QString& id) { return m_service->removeRule(id.toStdString()); }
void ForwardingConnection::startAll() { m_service->startAll(); }
void ForwardingConnection::stopAll() { m_service->stopAll(); }
std::vector<ForwardRule> ForwardingConnection::rules() const { return m_service->rules(); }
std::optional<ForwardStatus> ForwardingConnection::status(const QString& id) const { return m_service->status(id.toStdString()); }

}  // namespace st::forwarding
