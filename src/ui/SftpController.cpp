#include "ui/SftpController.h"

#include <QDir>
#include <QTimer>

#include "app/AppPaths.h"
#include "common/Logger.h"
#include "sessions/SessionLauncher.h"
#include "sessions/SessionManager.h"
#include "sftp/SftpConnection.h"
#include "ui/Question.h"
#include "ui/ReconnectScheduler.h"
#include "ui/SftpBrowser.h"
#include "ui/SshDialogs.h"

namespace st::ui {

using st::sftp::SftpConnection;

SftpController::SftpController(QObject* parent) : QObject(parent) {
    connect(&LockWatch::instance(), &LockWatch::changed, this, &SftpController::retryHeld);
}

SftpController::~SftpController() { shutdown(); }

SftpController::Active* SftpController::find(Id id) {
    for (auto& a : m_active) {
        if (a->id == id) {
            return a.get();
        }
    }
    return nullptr;
}

const SftpController::Active* SftpController::find(Id id) const {
    for (const auto& a : m_active) {
        if (a->id == id) {
            return a.get();
        }
    }
    return nullptr;
}

SftpBrowser* SftpController::browser(Id id) const {
    const Active* a = find(id);
    return a != nullptr ? a->browser.data() : nullptr;
}

SftpConnection* SftpController::connection(Id id) const {
    const Active* a = find(id);
    return a != nullptr ? a->connection.get() : nullptr;
}

std::vector<SftpController::Id> SftpController::ids() const {
    std::vector<Id> out;
    for (const auto& a : m_active) {
        out.push_back(a->id);
    }
    return out;
}

bool SftpController::start(Active& a, QString& error) {
    st::ssh::SshSessionConfig config;
    st::security::SecureString password, passphrase;
    std::vector<st::security::SecureString> hopPasswords, hopPassphrases;
    QString startPath = a.launch.startPath;
    if (a.launch.savedSessionId) {
        if (m_manager == nullptr) {
            error = tr("Saved sessions are not available (the session database could not be opened).");
            return false;
        }
        st::sessions::SessionLauncher launcher(*m_manager, st::shell::systemDiscoveryEnvironment());
        auto prepared = launcher.prepare(*a.launch.savedSessionId);
        if (!prepared.ok()) {
            error = QString::fromStdString(prepared.error().message);
            return false;
        }
        st::sessions::LaunchPlan plan = std::move(prepared).value();
        if (!plan.ssh) {
            error = tr("SFTP is only available for SSH sessions.");
            return false;
        }
        config = *plan.ssh;
        password = std::move(plan.password);
        passphrase = std::move(plan.passphrase);
        hopPasswords = std::move(plan.hopPasswords);
        hopPassphrases = std::move(plan.hopPassphrases);
        if (auto session = m_manager->getSession(*a.launch.savedSessionId); session.ok()) {
            startPath = QString::fromStdString(session.value().ssh.sftpStartPath);
        }
    } else {
        config = a.launch.config;
    }
    std::shared_ptr<st::security::HostKeyStore> store = m_hostKeys ? m_hostKeys() : nullptr;
    if (!store) {
        if (!m_ownedStore) {
            m_ownedStore = std::make_shared<st::security::KnownHostsFile>(
                QDir(st::app::AppPaths::resolve().dataDir).filePath(QStringLiteral("known_hosts")).toStdString());
        }
        store = m_ownedStore;
    }
    auto connection = std::make_unique<SftpConnection>(std::move(config), std::move(store));
    connection->setCredentials(std::move(password), std::move(passphrase));
    for (std::size_t i = 0; i < hopPasswords.size(); ++i) {
        connection->setHopCredentials(i, std::move(hopPasswords[i]), std::move(hopPassphrases[i]));
    }
    // The terminal's dialogs, over the window that shows the browser.
    new SshPromptHandler(connection->interaction(), connection.get(), windowOf(a.browser, m_dialogParent), [this, id = a.id] { holdQuestion(id); });
    a.browser->setStartPath(startPath);
    const Id id = a.id;
    const SftpConnection* raw = connection.get();
    connect(connection.get(), &SftpConnection::finished, this,
            [this, id, raw](const st::sftp::SftpError& e) { onConnectionFinished(id, raw, e); });
    connect(connection.get(), &SftpConnection::stateChanged, this, [this, id, raw](st::sftp::SftpState s) {
        Active* active = find(id);
        if (s == st::sftp::SftpState::Ready && active != nullptr && active->connection.get() == raw) {
            active->listed = true;
            if (active->reconnect) active->reconnect->connected();
        }
    });
    a.connection = std::move(connection);
    a.browser->setConnection(a.connection.get());
    a.connection->open();
    ST_INFO("sftp", "SFTP browser {} opened ({})", a.id, a.launch.savedSessionId ? "saved session" : "unsaved connection");
    return true;
}

std::optional<SftpController::Id> SftpController::openForSaved(const QString& sessionId) {
    if (m_shuttingDown) {
        return std::nullopt;
    }
    if (m_manager == nullptr) {
        emit errorOccurred(tr("Saved sessions are not available (the session database could not be opened)."));
        return std::nullopt;
    }
    auto session = m_manager->getSession(sessionId.toStdString());
    if (!session.ok()) {
        emit errorOccurred(tr("Cannot open SFTP: %1").arg(QString::fromStdString(session.error().message)));
        return std::nullopt;
    }
    if (session.value().protocol != st::sessions::Protocol::Ssh) {
        emit errorOccurred(tr("SFTP is only available for SSH sessions."));  // local-shell sessions never offer it
        return std::nullopt;
    }
    Launch launch;
    launch.savedSessionId = session.value().id;
    launch.title = QString::fromStdString(session.value().name);
    return [&]() -> std::optional<Id> {
        auto a = std::make_unique<Active>();
        a->id = ++m_next;
        a->launch = std::move(launch);
        a->browser = new SftpBrowser();
        a->browser->setTitle(a->launch.title);
        if (m_dialogsFactory) {
            m_dialogsFactory(*a->browser);
        }
        QString error;
        if (!start(*a, error)) {
            delete a->browser.data();
            emit errorOccurred(tr("Cannot open SFTP: %1").arg(error));
            return std::nullopt;
        }
        connect(a->browser.data(), &SftpBrowser::reconnectRequested, this, [this, id = a->id] { reconnect(id); });
    // Queued: the editor emits from deep inside its own handlers; the check may close (and destroy) the browser.
    connect(a->browser->remoteEditor(), &RemoteEditManager::busyChanged, this, &SftpController::checkCloseUploads, Qt::QueuedConnection);
        const Id id = a->id;
        SftpBrowser* b = a->browser.data();
        const QString title = a->launch.title;
        m_active.push_back(std::move(a));
        emit opened(id, b, title);
        return id;
    }();
}

std::optional<SftpController::Id> SftpController::openForConfig(const st::ssh::SshSessionConfig& config, const QString& title,
                                                                const QString& startPath) {
    if (m_shuttingDown) {
        return std::nullopt;
    }
    if (const auto problem = st::ssh::validate(config)) {
        emit errorOccurred(tr("Cannot open SFTP: %1").arg(QString::fromStdString(*problem)));
        return std::nullopt;
    }
    auto a = std::make_unique<Active>();
    a->id = ++m_next;
    a->launch.config = config;
    a->launch.title = title.isEmpty() ? QString::fromStdString(st::ssh::displayName(config)) : title;
    a->launch.startPath = startPath;
    a->browser = new SftpBrowser();
    a->browser->setTitle(a->launch.title);
    if (m_dialogsFactory) {
        m_dialogsFactory(*a->browser);
    }
    QString error;
    if (!start(*a, error)) {
        delete a->browser.data();
        emit errorOccurred(tr("Cannot open SFTP: %1").arg(error));
        return std::nullopt;
    }
    connect(a->browser.data(), &SftpBrowser::reconnectRequested, this, [this, id = a->id] { reconnect(id); });
    // Queued: the editor emits from deep inside its own handlers; the check may close (and destroy) the browser.
    connect(a->browser->remoteEditor(), &RemoteEditManager::busyChanged, this, &SftpController::checkCloseUploads, Qt::QueuedConnection);
    const Id id = a->id;
    SftpBrowser* b = a->browser.data();
    const QString t = a->launch.title;
    m_active.push_back(std::move(a));
    emit opened(id, b, t);
    return id;
}

void SftpController::retire(std::unique_ptr<SftpConnection> connection, bool graceful) {
    if (!connection) {
        return;
    }
    if (connection->isFinished() || !graceful) {
        connection->abort();
        connection.reset();  // joins the worker; it was told to stop and the socket was shut down, so this is prompt
        return;
    }
    SftpConnection* raw = connection.get();
    m_closing.push_back(std::move(connection));
    connect(raw, &SftpConnection::finished, this, [this, raw] {
        QTimer::singleShot(0, this, [this, raw] {
            std::erase_if(m_closing, [raw](const auto& c) { return c.get() == raw; });
        });
    });
    raw->close();  // cancels transfers, removes remote temporaries, disconnects; aborts itself after 3 s at the latest
}

void SftpController::close(Id id) {
    const auto it = std::find_if(m_active.begin(), m_active.end(), [id](const auto& a) { return a->id == id; });
    if (it == m_active.end()) {
        return;
    }
    std::unique_ptr<Active> a = std::move(*it);
    m_active.erase(it);
    if (a->browser) {
        a->browser->setConnection(nullptr);  // stop listening before the connection goes
    }
    emit closed(id);  // the host removes the tab
    ST_INFO("sftp", "SFTP browser {} closed", id);
    retire(std::move(a->connection), true);
    delete a->browser.data();
}

ReconnectScheduler* SftpController::reconnectScheduler(Id id) const {
    const Active* a = find(id);
    return a != nullptr ? a->reconnect.get() : nullptr;
}

namespace {
st::ssh::ConnectionEnd classify(const st::sftp::SftpError& e) {
    using st::sftp::SftpErrorKind;
    using st::ssh::EndCause;
    using K = st::ssh::SshErrorKind;
    if (!e) return {EndCause::LocalRequest, K::None};
    if (e.sshKind != K::None) return {EndCause::Failure, e.sshKind};
    switch (e.kind) {
        case SftpErrorKind::ConnectionLost: return {EndCause::UnexpectedEnd, K::None};
        case SftpErrorKind::Cancelled: return {EndCause::LocalRequest, K::None};
        case SftpErrorKind::AuthenticationFailed: return {EndCause::Failure, K::AuthenticationFailed};
        case SftpErrorKind::HostKeyRejected: return {EndCause::Failure, K::HostKeyRejected};
        case SftpErrorKind::HostKeyChanged: return {EndCause::Failure, K::HostKeyChanged};
        default: return {EndCause::Failure, K::Internal};
    }
}
}  // namespace

void SftpController::onConnectionFinished(Id id, const SftpConnection* connection, const st::sftp::SftpError& error) {
    Active* a = find(id);
    if (a == nullptr || a->connection.get() != connection || m_shuttingDown || !a->launch.savedSessionId || m_manager == nullptr) {
        return;  // closed, replaced, Quick Connect, or no database: no automatic reconnect
    }
    if (a->held) return;  // retryHeld() makes the next attempt
    if (a->listed && a->browser) {
        a->resumePath = QString::fromStdString(a->browser->currentPath().str());
    }
    a->listed = false;
    auto session = m_manager->getSession(*a->launch.savedSessionId);
    if (!session.ok() || session.value().ssh.reconnectMode == st::ssh::ReconnectMode::Off) {
        if (a->reconnect) {
            a->reconnect.reset();
            if (a->browser) a->browser->setReconnectScheduler(nullptr);
        }
        return;
    }
    st::ssh::ReconnectSettings settings = m_reconnectTiming;
    settings.mode = session.value().ssh.reconnectMode;
    settings.maxAttempts = session.value().ssh.reconnectMaxAttempts;
    if (!a->reconnect) {
        a->reconnect = std::make_unique<ReconnectScheduler>(settings, nullptr, m_reconnectSeed);
        connect(a->reconnect.get(), &ReconnectScheduler::attemptRequested, this, [this, id] { autoReconnect(id); });
        connect(a->reconnect.get(), &ReconnectScheduler::cancelled, this, [this, id] {
            if (Active* x = find(id); x != nullptr && x->connection && !x->connection->isFinished()) x->connection->abort();
        });
        if (a->browser) a->browser->setReconnectScheduler(a->reconnect.get());
    } else if (a->reconnect->settings().mode != settings.mode || a->reconnect->maxAttempts() != settings.maxAttempts) {
        a->reconnect->setSettings(settings);
    }
    a->reconnect->connectionEnded(classify(error), QString::fromStdString(error.message));
}

void SftpController::autoReconnect(Id id) {
    Active* a = find(id);
    if (a == nullptr || m_shuttingDown) {
        return;
    }
    // Continue where the user was, not at the session's start directory.
    const QString resumePath = a->resumePath;
    ST_INFO("sftp", "automatic reconnect of SFTP browser {} (attempt {})", id, a->reconnect ? a->reconnect->attempt() : 0);
    retire(std::move(a->connection), false);
    QString error;
    if (!start(*a, error)) {
        if (a->reconnect) {
            a->reconnect->connectionEnded({st::ssh::EndCause::Failure, st::ssh::SshErrorKind::InvalidConfiguration}, error);
        }
        return;
    }
    if (a->browser && !resumePath.isEmpty()) a->browser->setStartPath(resumePath);
}

// Docs: security/locking.md, "Questions". The attempt ends without an answer and is made again when the window is unlocked.
void SftpController::holdQuestion(Id id) {
    Active* a = find(id);
    if (a == nullptr || m_shuttingDown || !a->connection) return;
    ST_INFO("sftp", "SFTP browser {} needs an answer while its window is locked: the attempt ends, nothing was accepted or sent", id);
    a->held = true;
    a->connection->abort();
    QTimer::singleShot(0, this, &SftpController::retryHeld);  // unlocked meanwhile?
}

void SftpController::retryHeld() {
    for (const Id id : ids()) {
        Active* a = find(id);
        if (a == nullptr || !a->held || m_shuttingDown || LockWatch::instance().covers(a->browser)) continue;
        a->held = false;
        const QString resumePath = a->resumePath;
        if (reconnect(id) && !resumePath.isEmpty()) {
            if (SftpBrowser* b = browser(id)) b->setStartPath(resumePath);
        }
    }
}

bool SftpController::reconnect(Id id) {
    Active* a = find(id);
    if (a == nullptr || m_shuttingDown) {
        return false;
    }
    ST_INFO("sftp", "manual reconnect of SFTP browser {}", id);
    retire(std::move(a->connection), false);
    QString error;
    if (!start(*a, error)) {
        emit errorOccurred(tr("Cannot reconnect: %1").arg(error));
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- Phase 13: edited files that were not uploaded

QList<UnsavedEdit> SftpController::unsavedFor(const std::vector<Id>& ids) {
    QList<UnsavedEdit> out;
    for (const Id id : ids) {
        if (SftpBrowser* b = browser(id)) out += b->remoteEditor()->unsavedEdits();
    }
    return out;
}

bool SftpController::hasUnsavedEdits() { return !unsavedFor(ids()).isEmpty(); }

int SftpController::unsavedEditsOf(const std::string& savedSessionId) {
    std::vector<Id> mine;
    for (const auto& a : m_active) {
        if (a->launch.savedSessionId == std::optional(savedSessionId)) mine.push_back(a->id);
    }
    return static_cast<int>(unsavedFor(mine).size());
}

void SftpController::requestClose(Id id) {
    (void)beginClose({id}, [this, id] { close(id); });
}

bool SftpController::requestCloseAll(std::function<void()> proceed) { return beginClose(ids(), std::move(proceed)); }

bool SftpController::beginClose(std::vector<Id> ids, std::function<void()> proceed) {
    if (m_closePlan) {
        emit message(tr("Edited files are still being uploaded or a question about them is open."));
        return false;
    }
    if (unsavedFor(ids).isEmpty()) {
        if (proceed) proceed();
        return true;
    }
    m_closePlan = std::make_unique<ClosePlan>();
    m_closePlan->ids = std::move(ids);
    m_closePlan->proceed = std::move(proceed);
    askAboutUnsaved(QString());
    return true;
}

void SftpController::askAboutUnsaved(const QString& problem) {
    const QList<UnsavedEdit> files = unsavedFor(m_closePlan->ids);
    if (files.isEmpty()) {
        finishClose();
        return;
    }
    // It comes back on its own when an upload failed, perhaps after its window was locked.
    if (const DialogParent place = windowOf(browser(m_closePlan->ids.front()), m_dialogParent); place.locked()) {
        whenUnlocked(this, place, [this, problem, token = m_closePlan->token] {
            if (m_closePlan && m_closePlan->token == token && !m_closePlan->uploading) askAboutUnsaved(problem);
        });
        return;
    }
    const quint64 token = ++m_closeToken;
    m_closePlan->token = token;
    QPointer<SftpController> self(this);
    UnsavedEditsAnswerFn answer = [self, token](const UnsavedEditsAnswer& a) {
        if (self) self->onUnsavedAnswer(token, a);
    };
    if (m_unsavedPrompt) {
        const auto prompt = m_unsavedPrompt;  // a copy: the prompt may outlive anything it touches
        prompt(files, problem, std::move(answer));
    } else {
        askAboutUnsavedEdits(windowOf(browser(m_closePlan->ids.front()), m_dialogParent)(), files, problem, std::move(answer));
    }
}

void SftpController::onUnsavedAnswer(quint64 token, const UnsavedEditsAnswer& a) {
    // Only the answer to the question that is open counts (each question has its own token).
    if (!m_closePlan || m_closePlan->token != token || m_closePlan->uploading) return;
    m_closePlan->token = 0;
    switch (a.choice) {
        case UnsavedEditsChoice::Cancel:
            m_closePlan.reset();
            return;
        case UnsavedEditsChoice::Discard:
            for (const Id id : m_closePlan->ids) {
                if (SftpBrowser* b = browser(id)) b->remoteEditor()->discardAll();
            }
            finishClose();
            return;
        case UnsavedEditsChoice::SaveCopies: {
            QStringList failed;
            for (const Id id : m_closePlan->ids) {
                if (SftpBrowser* b = browser(id)) failed += b->remoteEditor()->saveUnsavedCopies(a.folder);
            }
            if (failed.isEmpty()) {
                emit message(tr("Copies of the edited files were saved in %1.").arg(QDir::toNativeSeparators(a.folder)));
                finishClose();
            } else {
                askAboutUnsaved(tr("These files could not be saved in %1: %2.").arg(QDir::toNativeSeparators(a.folder), failed.join(QStringLiteral(", "))));
            }
            return;
        }
        case UnsavedEditsChoice::Upload:
            m_closePlan->uploading = true;
            emit message(tr("Uploading edited files before closing..."));
            for (const Id id : m_closePlan->ids) {
                if (SftpBrowser* b = browser(id)) b->remoteEditor()->uploadUnsaved();
            }
            // Uploads, checks and questions report through busyChanged (queued); this covers the case that nothing could start.
            QTimer::singleShot(0, this, &SftpController::checkCloseUploads);
            return;
    }
}

void SftpController::checkCloseUploads() {
    if (!m_closePlan || !m_closePlan->uploading) return;
    for (const Id id : m_closePlan->ids) {
        if (SftpBrowser* b = browser(id); b != nullptr && b->remoteEditor()->isBusy()) return;  // busyChanged comes again
    }
    m_closePlan->uploading = false;
    if (unsavedFor(m_closePlan->ids).isEmpty()) {
        finishClose();
        return;
    }
    bool connected = true;
    for (const Id id : m_closePlan->ids) {
        const auto* c = connection(id);
        connected = connected && c != nullptr && st::sftp::acceptsRequests(c->state());
    }
    askAboutUnsaved(connected ? tr("Not every file could be uploaded (see the status bar).")
                              : tr("Not every file could be uploaded: the connection to the server is down."));
}

void SftpController::finishClose() {
    if (!m_closePlan) return;
    auto proceed = std::move(m_closePlan->proceed);
    m_closePlan.reset();
    if (proceed) proceed();
}

void SftpController::shutdown() {
    m_shuttingDown = true;
    m_closePlan.reset();
    for (auto& a : m_active) {
        if (a->browser) a->browser->setReconnectScheduler(nullptr);
        a->reconnect.reset();
    }
    for (auto& a : m_active) {
        if (a->browser) {
            a->browser->setConnection(nullptr);
        }
        if (a->connection) {
            a->connection->abort();
        }
    }
    for (auto& c : m_closing) {
        c->abort();
    }
    m_closing.clear();  // each destructor joins its (already stopping) worker
    for (auto& a : m_active) {
        a->connection.reset();
        delete a->browser.data();
    }
    m_active.clear();
}

}  // namespace st::ui
