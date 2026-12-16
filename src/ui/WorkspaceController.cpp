#include "ui/WorkspaceController.h"

#include <QMessageBox>
#include <QPushButton>

#include "conn/RawTcpTransport.h"
#include "conn/SerialTransport.h"
#include "conn/TelnetTransport.h"

#include <QDir>
#include <QPointer>
#include <algorithm>
#include <chrono>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "app/AppPaths.h"
#include "common/Logger.h"
#include "security/HostKeyStore.h"
#include "sessions/SessionLauncher.h"
#include "sessions/SessionManager.h"
#include "terminal/SecretPrompt.h"
#include "terminal/TerminalSession.h"
#include "ui/ActiveTerminal.h"
#include "ui/LogonRunner.h"
#include "ui/Scratchpad.h"
#include "ui/MacroRecorder.h"
#include "ui/MacroRunner.h"
#include "ui/ReconnectScheduler.h"
#include "ui/TextFileDialogs.h"
#include "ui/TextFileIo.h"
#include "terminal/TerminalTransport.h"
#include "workspace/WorkspaceState.h"

namespace st::ui {

using namespace st::workspace;
using st::sessions::TerminalProfile;

namespace {
constexpr std::size_t kMaxClosedTabs = 10;
constexpr int kSaveDelayMs = 1500;
constexpr int kMarksIntervalMs = 1000;

std::int64_t monotonicMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string toStd(const QString& s) { return s.toStdString(); }

/// Whether input about to go to this pane is part of a secret answer. Once a prompt was seen, the pane stays secret
/// until Enter, Ctrl+C or Ctrl+D reached it (SecretInput::sent), whatever the server echoes meanwhile.
bool secretInputNow(ActiveTerminal& t) { return t.atSecretPrompt(); }
}  // namespace

WorkspaceController::WorkspaceController(QObject* parent) : QObject(parent), m_locks(std::make_unique<LockService>(*this)) {
    m_saveTimer.setSingleShot(true);
    m_saveTimer.setInterval(kSaveDelayMs);
    connect(&m_saveTimer, &QTimer::timeout, this, [this] { saveWorkspace(); });
    m_marksTimer.setInterval(kMarksIntervalMs);
    connect(&m_marksTimer, &QTimer::timeout, this, [this] { updateMarks(monotonicMs()); });
    m_marksTimer.start();
    // A slow connection gives its place in the connect queue back after a while (LaunchPolicy::slowConnectMs).
    m_slotTimer.setSingleShot(true);
    connect(&m_slotTimer, &QTimer::timeout, this, [this] {
        pumpQueue();
        if (!m_queue.empty() && m_policy.slowConnectMs > 0) m_slotTimer.start(std::max(50, m_policy.slowConnectMs / 4));
    });
    m_restoreTimer.setSingleShot(true);
    connect(&m_restoreTimer, &QTimer::timeout, this, [this] {
        // One launch per tick keeps the GUI responsive while a large layout is brought back.
        while (!m_restoreQueue.empty()) {
            const PaneId id = m_restoreQueue.front();
            m_restoreQueue.pop_front();
            if (ActiveTerminal* t = terminal(id); t != nullptr && !t->hasStarted() && t->status() == PaneStatus::Idle) {
                launch(id);
                break;
            }
        }
        if (!m_restoreQueue.empty() && !m_shuttingDown) {
            m_restoreTimer.start(m_policy.restoreIntervalMs);
        }
    });
}

WorkspaceController::~WorkspaceController() {
    if (m_manager != nullptr) m_manager->removeObserver(m_sessionObserver);
    destroyAllTerminals();
}

void WorkspaceController::setSessionManager(st::sessions::SessionManager* manager) {
    if (m_manager != nullptr) m_manager->removeObserver(m_sessionObserver);
    m_manager = manager;
    if (m_manager != nullptr) {
        m_sessionObserver = m_manager->addObserver([this](const st::sessions::Change& c) {
            if (c.kind == st::sessions::Change::Kind::Sessions) refreshColors();  // an edited colour shows on open tabs
        });
    }
}

void WorkspaceController::setDataDirectory(const QString& dir) {
    m_dataDir = dir;
    m_hostKeys.reset();
}

std::shared_ptr<st::security::HostKeyStore> WorkspaceController::hostKeys() {
    if (!m_hostKeys) {
        m_hostKeys = std::make_shared<st::security::KnownHostsFile>(QDir(dataDirectory()).filePath(QStringLiteral("known_hosts")).toStdString());
    }
    return m_hostKeys;
}

TerminalProfile WorkspaceController::defaultProfile() const {
    if (m_manager != nullptr) {
        if (auto settings = m_manager->applicationSettings(); settings.ok()) {
            if (auto p = m_manager->getProfile(settings.value().defaultProfileId); p.ok()) {
                return std::move(p).value();
            }
        }
    }
    return TerminalProfile{};
}

ActiveTerminal* WorkspaceController::terminal(PaneId pane) const {
    const auto it = m_terminals.find(pane);
    return it != m_terminals.end() ? it->second.get() : nullptr;
}

ActiveTerminal* WorkspaceController::activeTerminal() const { return terminal(m_ws.activePane()); }

std::optional<st::ssh::SshSessionConfig> WorkspaceController::unsavedSshConfig(PaneId pane) const {
    const Pane* p = m_ws.pane(pane);
    const auto it = m_origins.find(pane);
    if (p == nullptr || p->kind != PaneKind::Unsaved || it == m_origins.end()) {
        return std::nullopt;
    }
    return it->second.ssh;
}

QString WorkspaceController::tabTitle(TabId tab) const {
    const Tab* t = m_ws.tab(tab);
    // A title that a program has set is output: while that is hidden, the tab shows what the user knows it by.
    if (t != nullptr && !t->customTitle && isOutputHidden(t->activePane)) return paneName(t->activePane);
    return QString::fromStdString(m_ws.displayTitle(tab));
}

int WorkspaceController::connectingCount() const {
    int n = 0;
    const std::int64_t now = monotonicMs();
    for (const auto& [id, t] : m_terminals) {
        if (!isConnecting(t->status())) continue;
        const auto since = m_connectingSince.find(id);
        if (m_policy.slowConnectMs > 0 && since != m_connectingSince.end() && now - since->second >= m_policy.slowConnectMs) continue;
        ++n;
    }
    return n;
}

void WorkspaceController::markDirty() {
    if (m_manager != nullptr && !m_shuttingDown) {
        m_saveTimer.start();
    }
}

// ------------------------------------------------------------- terminals

Scratchpad* WorkspaceController::scratchpad(PaneId pane) const {
    const auto it = m_pads.find(pane);
    return it != m_pads.end() ? it->second.data() : nullptr;
}

QWidget* WorkspaceController::paneWidget(PaneId pane) const {
    if (Scratchpad* pad = scratchpad(pane)) return pad;
    const ActiveTerminal* t = terminal(pane);
    return t != nullptr ? t->view() : nullptr;
}

std::optional<PaneId> WorkspaceController::openScratchpad(const QString& file, Placement placement) {
    Pane seed;
    seed.kind = PaneKind::Scratchpad;
    seed.localSpec = toStd(file);
    seed.title = toStd(tr("Scratchpad"));
    return place(std::move(seed), placement, {});
}

void WorkspaceController::createScratchpad(PaneId pane) {
    auto* pad = new Scratchpad;
    m_pads[pane] = pad;
    m_activity[pane] = {};
    m_activity[pane].marks.document = true;
    m_paneInfo[pane] = {};
    if (Pane* p = m_ws.pane(pane); p != nullptr && !p->localSpec.empty()) {
        QString why;
        if (!pad->openFile(QString::fromStdString(p->localSpec), &why)) {
            emit errorOccurred(tr("%1: %2").arg(QString::fromStdString(p->localSpec), why));
            p->localSpec.clear();
        }
    }
    const auto show = [this, pane] {
        const Scratchpad* s = scratchpad(pane);
        Pane* p = m_ws.pane(pane);
        if (s == nullptr || p == nullptr) return;
        p->title = toStd(s->title());
        p->localSpec = toStd(s->path());
        emit tabAppearanceChanged(p->tab);
        markDirty();
    };
    connect(pad, &Scratchpad::titleChanged, this, show);
    connect(pad, &Scratchpad::focused, this, [this, pane] { focusPane(pane); });
    show();
    if (isLocked(pane)) updateLock(pane);
}

QString WorkspaceController::dataDirectory() const { return m_dataDir.isEmpty() ? st::app::AppPaths::resolve().dataDir : m_dataDir; }

QList<RecoveredScratchpad> WorkspaceController::unsavedScratchpads() const {
    QList<RecoveredScratchpad> out;
    for (const auto& tab : m_ws.tabs()) {
        for (const PaneId id : m_ws.paneOrder(tab->id)) {
            const Scratchpad* pad = scratchpad(id);
            if (pad != nullptr && pad->isModified()) out.append({pad->path(), pad->unsavedText()});
        }
    }
    return out;
}

bool WorkspaceController::confirmCloseScratchpads() {
    const auto pads = m_pads;  // a question can close one
    for (const auto& [pane, pad] : pads) {
        if (!pad || !pad->isModified()) continue;
        focusPane(pane);  // the question is about what is in front
        if (!pad->confirmClose()) return false;
    }
    return true;
}

void WorkspaceController::createTerminalFor(PaneId pane) {
    if (const Pane* s = m_ws.pane(pane); s != nullptr && s->kind == PaneKind::Scratchpad) {
        createScratchpad(pane);
        return;
    }
    const Pane* p = m_ws.pane(pane);
    TerminalProfile profile;
    bool resolved = false;
    QString sessionName = p != nullptr ? QString::fromStdString(p->title) : QString();
    if (p != nullptr && p->kind == PaneKind::Saved && m_manager != nullptr) {
        if (auto s = m_manager->getSession(p->savedSessionId); s.ok()) {
            sessionName = QString::fromStdString(s.value().name);
            if (auto prof = m_manager->profileFor(s.value()); prof.ok()) {
                profile = std::move(prof).value();
                resolved = true;
            }
        }
    }
    if (!resolved) {
        profile = defaultProfile();
    }
    auto term = std::make_unique<ActiveTerminal>(pane, profile);
    term->setLogSessionName(sessionName);
    connect(term.get(), &ActiveTerminal::loggingStarted, this,
            [this](const QString& path) { emit message(tr("Terminal logging started: %1").arg(path)); });
    connect(term.get(), &ActiveTerminal::loggingFailed, this, [this](const QString& m) { emit errorOccurred(m); });
    term->view()->setWorkspaceInputHandlers(
        [this, pane](const QByteArray& bytes) { routeKeyboardInput(pane, bytes); },
        [this, pane](const QString& text) { routePasteInput(pane, text); });
    connect(term.get(), &ActiveTerminal::statusChanged, this, [this, pane](PaneStatus s) { onStatusChanged(pane, s); });
    connect(term.get(), &ActiveTerminal::titleChanged, this, [this, pane](const QString& t) { onTitleChanged(pane, t); });
    connect(term.get(), &ActiveTerminal::focused, this, [this, pane] { focusPane(pane); });
    connect(term.get(), &ActiveTerminal::securityChanged, this,
            [this, pane](bool unencrypted, const QString& description) { emit paneSecurityChanged(pane, unencrypted, description); });
    connect(term.get(), &ActiveTerminal::agentForwardingChanged, this,
            [this, pane](bool active, int, quint64 requests) { emit agentForwardingChanged(pane, active, requests); });
    connect(term.get(), &ActiveTerminal::questionHeld, this, [this, pane] { holdQuestion(pane); });
    connect(term.get(), &ActiveTerminal::connectionEnded, this,
            [this, pane](const st::ssh::ConnectionEnd& end, const QString& reason) { onConnectionEnded(pane, end, reason); });
    term->setSendRefusal([this, pane]() -> std::optional<QString> { return isLocked(pane) ? std::optional(tr("the session is locked")) : std::nullopt; });
    term->transfer()->setDialogs(m_transferDialogs);
    term->transfer()->setQuestionPlace(questionPlace(pane));
    term->transfer()->setAutoDetect(m_transferAutoDetect);
    connect(term->transfer(), &TerminalTransfer::progressChanged, this,
            [this, pane](const st::sftp::TransferProgress& p) { emit transferProgress(pane, p); });
    connect(term->transfer(), &TerminalTransfer::activeChanged, this, [this, pane](bool active) {
        if (active) {  // nothing is sent alongside a transfer
            cancelMacro(pane, tr("stopped: a file transfer started in this pane."));
            if (ActiveTerminal* t = terminal(pane)) t->sendQueue()->stop(tr("a file transfer started"));
        }
        emit transferActiveChanged(pane, active);
    });
    connect(term.get(), &ActiveTerminal::cleanExit, this, [this, pane] {
        QTimer::singleShot(0, this, [this, pane] {
            if (m_ws.pane(pane) != nullptr) {
                closePane(pane);
            }
        });
    });
    connect(term->view(), &TerminalView::contextMenuOpening, this, [this, pane](QMenu* menu) { emit paneMenuRequested(pane, menu); });
    const auto logging = [this, pane](LogCommand command) {
        if (!refuse(pane)) emit loggingRequested(pane, command);
    };
    connect(term->view(), &TerminalView::startLoggingRequested, this, [logging] { logging(LogCommand::Start); });
    connect(term->view(), &TerminalView::toggleLoggingPauseRequested, this, [logging] { logging(LogCommand::TogglePause); });
    connect(term->view(), &TerminalView::stopLoggingRequested, this, [logging] { logging(LogCommand::Stop); });
    if (m_transferDialogsFactory) term->transfer()->setDialogs(m_transferDialogsFactory(pane));
    m_terminals[pane] = std::move(term);
    m_activity[pane] = {};
    m_colors.erase(pane);
    m_paneInfo[pane] = {};
    if (p != nullptr && p->kind == PaneKind::Saved && m_manager != nullptr) {
        if (auto s = m_manager->getSession(p->savedSessionId); s.ok()) {
            m_colors[pane] = s.value().tabColor;
            m_paneInfo[pane].name = QString::fromStdString(s.value().name);
            m_paneInfo[pane].target = QString::fromStdString(st::sessions::endpointOf(s.value()));
        }
    }
    if (isLocked(pane)) updateLock(pane);
}

void WorkspaceController::setTransferDialogs(TerminalTransferDialogs dialogs) {
    m_transferDialogsFactory = {};
    m_transferDialogs = std::move(dialogs);
    for (auto& [pane, term] : m_terminals) term->transfer()->setDialogs(m_transferDialogs);
}

void WorkspaceController::setTransferDialogsFactory(std::function<TerminalTransferDialogs(PaneId)> factory) {
    m_transferDialogsFactory = std::move(factory);
    for (auto& [pane, term] : m_terminals) term->transfer()->setDialogs(m_transferDialogsFactory(pane));
}

void WorkspaceController::setTransferAutoDetect(bool on) {
    m_transferAutoDetect = on;
    for (auto& [pane, term] : m_terminals) term->transfer()->setAutoDetect(on);
}

void WorkspaceController::destroyTerminal(PaneId pane) {
    if (m_logon.erase(pane) > 0) {
        emit logonStateChanged(pane);
    }
    if (const auto it = m_macros.find(pane); it != m_macros.end()) {
        it->second.release()->deleteLater();  // it may be inside one of its own signals
        m_macros.erase(it);
        emit macroStateChanged(pane);
    }
    if (m_reconnect.erase(pane) > 0) {
        emit reconnectStateChanged(pane);
    }
    m_activity.erase(pane);
    m_colors.erase(pane);
    m_paneInfo.erase(pane);
    m_connectingSince.erase(pane);
    m_heldPanes.erase(pane);
    m_broadcastPanes.erase(pane);
    if (m_broadcastPanes.empty() && m_broadcastMode == BroadcastMode::SelectedPanes) setBroadcastMode(BroadcastMode::Disabled);
    if (const auto pad = m_pads.find(pane); pad != m_pads.end()) {
        delete pad->second.data();
        m_pads.erase(pad);
    }
    const auto it = m_terminals.find(pane);
    if (it == m_terminals.end()) {
        return;
    }
    it->second->requestShutdown();
    std::unique_ptr<ActiveTerminal> doomed = std::move(it->second);
    m_terminals.erase(it);
    doomed.reset();  // releases view, transport, session
}

void WorkspaceController::onStatusChanged(PaneId pane, PaneStatus status) {
    Pane* p = m_ws.pane(pane);
    if (p == nullptr) {
        return;
    }
    p->status = status;
    ST_INFO("workspace", "pane {} status {}", pane, toString(status));
    if (isConnecting(status)) m_connectingSince.try_emplace(pane, monotonicMs());
    else m_connectingSince.erase(pane);
    if (status == PaneStatus::Running && p->kind == PaneKind::Unsaved) recordRecent(pane);
    if (const auto info = m_paneInfo.find(pane); info != m_paneInfo.end()) {
        if (status == PaneStatus::Running) {
            info->second.connectedAt = monotonicMs();
            info->second.endedAt = -1;
        } else if (info->second.connectedAt >= 0 && info->second.endedAt < 0) {
            info->second.endedAt = monotonicMs();
        }
    }
    if (status == PaneStatus::Disconnected || status == PaneStatus::Failed) {
        ST_INFO("workspace", "session {} on pane {} ended", p->savedSessionId.empty() ? std::string("(unsaved)") : p->savedSessionId, pane);
    }
    if (Activity& a = m_activity[pane]; status == PaneStatus::Running) {
        a.since = monotonicMs();
    } else {
        a.since = -1;  // only a connected pane can be idle
        a.marks.idleMinutes = 0;
    }
    if (ActiveTerminal* t = terminal(pane); t != nullptr && !isLive(status)) {
        t->sendQueue()->stop(tr("the connection ended"));  // never for the next one
        if (!isConnecting(status)) t->stopCapture(tr("the connection ended"));
    }
    if (status == PaneStatus::Running) {
        if (const auto it = m_reconnect.find(pane); it != m_reconnect.end()) {
            it->second->connected();
        }
        startLogonActions(pane);  // once per login (a reconnect is a new login)
        if (ActiveTerminal* t = terminal(pane)) {
            t->setAntiIdle(antiIdle(pane), [this, pane] {
                const MacroRunner* macro = macroRunner(pane);
                const LogonRunner* logon = logonRunner(pane);
                return (macro != nullptr && macro->running()) || (logon != nullptr && logon->state() == LogonRunner::State::Running);
            });
        }
    } else if (status == PaneStatus::Failed || status == PaneStatus::Disconnected) {
        if (const auto it = m_logon.find(pane); it != m_logon.end() && it->second->state() == LogonRunner::State::Running) {
            // The device did not wait until somebody could answer: logged in again after unlocking.
            if (it->second->held()) m_heldPanes.insert(pane);
            it->second->cancel();
        }
        if (m_heldPanes.count(pane) != 0) QTimer::singleShot(0, this, [this, pane] { retryHeld(pane); });  // unlocked meanwhile
    }
    emit paneStatusChanged(pane, status);
    emit tabAppearanceChanged(p->tab);
    if (!isConnecting(status)) {
        pumpQueue();
    }
}

void WorkspaceController::onTitleChanged(PaneId pane, const QString& title) {
    Pane* p = m_ws.pane(pane);
    if (p == nullptr) {
        return;
    }
    p->title = toStd(title.left(256));
    emit tabAppearanceChanged(p->tab);
}

// --------------------------------------------------------------- placing

std::optional<PaneId> WorkspaceController::place(Pane seed, Placement placement, Origin origin) {
    if (m_shuttingDown) {
        emit errorOccurred(tr("The application is shutting down."));
        return std::nullopt;
    }
    if (windowLockScope(m_ws.activeWindowId()) != LockScope::None) {
        emit errorOccurred(tr("The window is locked."));
        return std::nullopt;
    }
    if (m_ws.tabs().empty() || m_ws.activePane() == kNoId) {
        placement = Placement::NewTab;
    }
    if (placement == Placement::CurrentPane) {
        if (refuse(m_ws.activePane())) return std::nullopt;  // it would end that session
        if (Scratchpad* pad = scratchpad(m_ws.activePane()); pad != nullptr && !pad->confirmClose()) return std::nullopt;
    }
    PaneId id = kNoId;
    TabId tab = kNoId;
    syncViewed();
    switch (placement) {
        case Placement::NewTab: {
            const auto created = m_ws.createTab(std::move(seed));
            id = created.pane;
            tab = created.tab;
            m_origins[id] = std::move(origin);
            createTerminalFor(id);
            ST_INFO("workspace", "tab {} created with pane {}", tab, id);
            emit tabAdded(tab);
            emit activeTabChanged(tab);
            break;
        }
        case Placement::NewPane: {
            const auto added = m_ws.splitPane(m_ws.activePane(), m_newPaneDirection, std::move(seed));
            if (!added) {
                emit errorOccurred(tr("The pane cannot be split any further."));
                return std::nullopt;
            }
            id = *added;
            tab = m_ws.pane(id)->tab;
            m_origins[id] = std::move(origin);
            createTerminalFor(id);
            ST_INFO("workspace", "pane {} created in tab {}", id, tab);
            emit layoutChanged(tab);
            break;
        }
        case Placement::CurrentPane: {
            id = m_ws.activePane();
            Pane* p = m_ws.pane(id);
            tab = p->tab;
            destroyTerminal(id);
            p->kind = seed.kind;
            p->savedSessionId = seed.savedSessionId;
            p->localSpec = seed.localSpec;
            p->title = seed.title;
            p->status = PaneStatus::Idle;
            m_origins[id] = std::move(origin);
            createTerminalFor(id);
            ST_INFO("workspace", "pane {} reused for a new session", id);
            emit layoutChanged(tab);
            break;
        }
    }
    emit activePaneChanged(tab, id);
    emit tabAppearanceChanged(tab);
    markDirty();
    return id;
}

std::optional<PaneId> WorkspaceController::openSaved(const QString& sessionId, Placement placement) {
    if (m_manager == nullptr) {
        emit errorOccurred(tr("Saved sessions are not available (the session database could not be opened)."));
        return std::nullopt;
    }
    auto session = m_manager->getSession(toStd(sessionId));
    if (!session.ok()) {
        emit errorOccurred(tr("Cannot open session: %1").arg(QString::fromStdString(session.error().message)));
        return std::nullopt;
    }
    Pane seed;
    seed.kind = PaneKind::Saved;
    seed.savedSessionId = session.value().id;
    seed.title = session.value().name;
    const auto id = place(std::move(seed), placement, {});
    if (id) {
        launch(*id);
    }
    return id;
}

std::optional<PaneId> WorkspaceController::openLocal(const QString& spec, Placement placement, const QString& workingDirectory,
                                                     bool keepFailedPane) {
    const auto shell = resolveShell(spec);
    if (!shell) {
        emit errorOccurred(tr("Shell '%1' is not installed or could not be found.").arg(spec.isEmpty() ? tr("(default)") : spec));
        ST_WARN("workspace", "requested shell not found");
        if (!keepFailedPane) return std::nullopt;
    }
    Pane seed;
    seed.kind = PaneKind::LocalShell;
    seed.localSpec = toStd(spec.trimmed());
    seed.title = shell ? QString::fromStdWString(shell->displayName).toStdString() : tr("No shell").toStdString();
    Origin origin;
    origin.workingDirectory = workingDirectory;
    const auto id = place(std::move(seed), placement, std::move(origin));
    if (id) {
        launch(*id);
    }
    return id;
}

std::optional<PaneId> WorkspaceController::openSsh(const st::ssh::SshSessionConfig& config, Placement placement) {
    if (const auto problem = st::ssh::validate(config)) {
        emit errorOccurred(tr("Cannot connect: %1").arg(QString::fromStdString(*problem)));
        return std::nullopt;
    }
    Pane seed;
    seed.kind = PaneKind::Unsaved;
    seed.title = st::ssh::displayName(config);
    Origin origin;
    origin.ssh = config;
    const auto id = place(std::move(seed), placement, std::move(origin));
    if (id) {
        launch(*id);
    }
    return id;
}

std::optional<PaneId> WorkspaceController::openUnsaved(std::string title, Origin origin, Placement placement) {
    Pane seed;
    seed.kind = PaneKind::Unsaved;
    seed.title = std::move(title);
    const auto id = place(std::move(seed), placement, std::move(origin));
    if (id) {
        launch(*id);
    }
    return id;
}

std::optional<PaneId> WorkspaceController::openTelnet(const st::conn::TelnetConfig& config, Placement placement) {
    if (const auto problem = st::conn::validate(config.endpoint)) {
        emit errorOccurred(tr("Cannot connect: %1").arg(QString::fromStdString(*problem)));
        return std::nullopt;
    }
    Origin origin;
    origin.telnet = config;
    return openUnsaved("telnet " + st::conn::displayEndpoint(config.endpoint), std::move(origin), placement);
}

std::optional<PaneId> WorkspaceController::openRawTcp(const st::conn::RawTcpConfig& config, Placement placement) {
    if (const auto problem = st::conn::validate(config.endpoint)) {
        emit errorOccurred(tr("Cannot connect: %1").arg(QString::fromStdString(*problem)));
        return std::nullopt;
    }
    Origin origin;
    origin.raw = config;
    return openUnsaved("raw " + st::conn::displayEndpoint(config.endpoint), std::move(origin), placement);
}

std::optional<PaneId> WorkspaceController::openSerial(const st::conn::SerialConfig& config, Placement placement) {
    if (const auto problem = st::conn::validate(config)) {
        emit errorOccurred(tr("Cannot open the serial port: %1").arg(QString::fromStdString(*problem)));
        return std::nullopt;
    }
    Origin origin;
    origin.serial = config;
    return openUnsaved(st::conn::displaySerial(config), std::move(origin), placement);
}

void WorkspaceController::startPhase10(ActiveTerminal& term, const std::optional<st::conn::TelnetConfig>& telnet,
                                       const std::optional<st::conn::RawTcpConfig>& raw, const std::optional<st::conn::SerialConfig>& serial) {
    if (telnet) {
        st::conn::TelnetConfig cfg = *telnet;
        if (cfg.terminalType.empty()) cfg.terminalType = term.profile().terminalType;
        term.startConnection(std::make_unique<st::conn::TelnetTransport>(cfg), QString::fromStdString(cfg.endpoint.host), true);
    } else if (raw) {
        term.startConnection(std::make_unique<st::conn::RawTcpTransport>(*raw), QString::fromStdString(raw->endpoint.host), true);
    } else if (serial) {
        term.startConnection(std::make_unique<st::conn::SerialTransport>(*serial, m_serialPorts), QString::fromStdString(serial->port), false);
    }
}

std::optional<PaneId> WorkspaceController::openLoopback(Placement placement) {
    Pane seed;
    seed.kind = PaneKind::Unsaved;
    seed.title = tr("Demo (loopback)").toStdString();
    const auto id = place(std::move(seed), placement, {});
    if (id) {
        launch(*id);
    }
    return id;
}

std::optional<PaneId> WorkspaceController::splitActivePane(SplitDirection direction) {
    const PaneId active = m_ws.activePane();
    if (active == kNoId || m_shuttingDown) {
        return std::nullopt;
    }
    const auto shell = resolveShell({});
    Pane seed;
    seed.kind = shell ? PaneKind::LocalShell : PaneKind::Unsaved;
    seed.title = shell ? QString::fromStdWString(shell->displayName).toStdString() : std::string("Terminal");
    const auto added = m_ws.splitPane(active, direction, std::move(seed));
    if (!added) {
        emit errorOccurred(tr("The pane cannot be split any further."));
        return std::nullopt;
    }
    const TabId tab = m_ws.pane(*added)->tab;
    m_origins[*added] = {};
    createTerminalFor(*added);
    ST_INFO("workspace", "pane {} created by split in tab {}", *added, tab);
    emit layoutChanged(tab);
    emit activePaneChanged(tab, *added);
    emit tabAppearanceChanged(tab);
    markDirty();
    if (shell) {
        launch(*added);
    } else {
        terminal(*added)->fail(tr("No local shell is available."));
    }
    return added;
}

// -------------------------------------------------------------- launching

std::vector<std::pair<QString, QString>> WorkspaceController::shellChoices() const {
    std::vector<std::pair<QString, QString>> out;
    for (const auto& s : m_shells) {
        QString spec;
        switch (s.type) {
            case st::shell::ShellType::Cmd: spec = QStringLiteral("cmd"); break;
            case st::shell::ShellType::WindowsPowerShell: spec = QStringLiteral("powershell"); break;
            case st::shell::ShellType::PowerShell: spec = QStringLiteral("pwsh"); break;
            default: spec = QString::fromStdWString(s.executablePath); break;
        }
        out.emplace_back(QString::fromStdWString(s.displayName), spec);
    }
    return out;
}

bool WorkspaceController::offersShellChoice(PaneId pane) const {
    const Pane* p = m_ws.pane(pane);
    return p != nullptr && p->kind == PaneKind::LocalShell && p->status == PaneStatus::Failed && !m_shuttingDown;
}

bool WorkspaceController::switchShell(PaneId pane, const QString& spec) {
    Pane* p = m_ws.pane(pane);
    if (p == nullptr || p->kind != PaneKind::LocalShell || terminal(pane) == nullptr || m_shuttingDown || refuse(pane)) return false;
    const auto shell = resolveShell(spec);
    if (!shell) {
        emit errorOccurred(tr("Shell '%1' is not installed or could not be found.").arg(spec));
        return false;
    }
    ST_INFO("workspace", "pane {}: starting another shell after a failure", pane);
    const TabId tab = p->tab;
    p->localSpec = toStd(spec.trimmed());
    p->title = QString::fromStdWString(shell->displayName).toStdString();
    destroyTerminal(pane);
    p->status = PaneStatus::Idle;
    createTerminalFor(pane);
    emit layoutChanged(tab);
    emit tabAppearanceChanged(tab);
    if (m_ws.activePane() == pane) emit activePaneChanged(tab, pane);
    launch(pane);
    return true;
}

std::optional<st::shell::ShellInfo> WorkspaceController::resolveShell(const QString& spec) const {
    QString key = spec.trimmed().toLower();
    // Phase 13: "cmd.exe", "powershell.exe" and "pwsh.exe" are the short names, not paths relative to the current folder.
    if (key == QStringLiteral("cmd.exe") || key == QStringLiteral("powershell.exe") || key == QStringLiteral("pwsh.exe")) key.chop(4);
    if (key.isEmpty()) {
        if (m_manager != nullptr) {
            if (auto s = m_manager->applicationSettings(); s.ok()) {
                std::optional<st::shell::ShellType> wanted;
                switch (s.value().defaultLocalShell) {
                    case st::sessions::LocalShellKind::Cmd: wanted = st::shell::ShellType::Cmd; break;
                    case st::sessions::LocalShellKind::WindowsPowerShell: wanted = st::shell::ShellType::WindowsPowerShell; break;
                    case st::sessions::LocalShellKind::PowerShell: wanted = st::shell::ShellType::PowerShell; break;
                    default: break;
                }
                if (wanted) {
                    for (const auto& sh : m_shells) {
                        if (sh.type == *wanted) {
                            return sh;
                        }
                    }
                }
            }
        }
        return st::shell::preferredShell(m_shells);
    }
    const std::vector<std::pair<QString, st::shell::ShellType>> aliases = {{QStringLiteral("cmd"), st::shell::ShellType::Cmd},
                                                                           {QStringLiteral("powershell"), st::shell::ShellType::WindowsPowerShell},
                                                                           {QStringLiteral("pwsh"), st::shell::ShellType::PowerShell}};
    for (const auto& [alias, type] : aliases) {
        if (key == alias) {
            for (const auto& s : m_shells) {
                if (s.type == type) {
                    return s;
                }
            }
        }
    }
    return st::shell::shellFromPath(QDir::toNativeSeparators(spec).toStdWString(), st::shell::systemDiscoveryEnvironment());
}

bool WorkspaceController::launchLocalPane(PaneId pane, ActiveTerminal& term, const QString& spec) {
    const auto shell = resolveShell(spec);
    if (!shell) {
        term.fail(tr("Shell '%1' is not installed or could not be found.").arg(spec.isEmpty() ? tr("(default)") : spec));
        return false;
    }
    st::shell::LocalShellConfig config;
    config.shell = *shell;
    if (const auto it = m_origins.find(pane); it != m_origins.end() && !it->second.workingDirectory.isEmpty()) {
        config.workingDirectoryMode = st::shell::WorkingDirectoryMode::Configured;
        config.workingDirectory = QDir::toNativeSeparators(it->second.workingDirectory).toStdWString();
    }
    term.startLocal(config);
    return true;
}

void WorkspaceController::launch(PaneId pane) {
    Pane* p = m_ws.pane(pane);
    ActiveTerminal* t = terminal(pane);
    if (p == nullptr || t == nullptr || m_shuttingDown) {
        return;
    }
    bool ssh = false;
    if (p->kind == PaneKind::Saved) {
        if (m_manager == nullptr) {
            t->fail(tr("Saved sessions are not available."));
            return;
        }
        auto s = m_manager->getSession(p->savedSessionId);
        if (!s.ok()) {
            t->fail(tr("The saved session no longer exists."));
            return;
        }
        // Network connections share the connect queue (serial ports and local shells do not need a slot).
        const auto protocol = s.value().protocol;
        ssh = protocol == st::sessions::Protocol::Ssh || protocol == st::sessions::Protocol::Telnet || protocol == st::sessions::Protocol::RawTcp;
    } else if (p->kind == PaneKind::Unsaved) {
        const auto it = m_origins.find(pane);
        ssh = it != m_origins.end() && (it->second.ssh.has_value() || it->second.telnet.has_value() || it->second.raw.has_value());
    }
    if (ssh && connectingCount() >= std::max(1, m_policy.maxConcurrentConnects)) {
        t->markQueued();
        m_queue.push_back(pane);
        if (m_policy.slowConnectMs > 0 && !m_slotTimer.isActive()) m_slotTimer.start(std::max(50, m_policy.slowConnectMs / 4));
        return;
    }
    launchNow(pane);
}

void WorkspaceController::launchNow(PaneId pane) {
    Pane* p = m_ws.pane(pane);
    ActiveTerminal* t = terminal(pane);
    if (p == nullptr || t == nullptr || m_shuttingDown) {
        return;
    }
    ST_INFO("workspace", "launching pane {} ({})", pane,
            p->kind == PaneKind::Saved ? "saved session " + p->savedSessionId : std::string(p->kind == PaneKind::LocalShell ? "local shell" : "unsaved"));
    switch (p->kind) {
        case PaneKind::Saved: {
            if (m_manager == nullptr) {
                t->fail(tr("Saved sessions are not available."));
                return;
            }
            st::sessions::SessionLauncher launcher(*m_manager, st::shell::systemDiscoveryEnvironment());
            auto prepared = launcher.prepare(p->savedSessionId);
            if (!prepared.ok()) {
                ST_WARN("workspace", "cannot launch pane {}: {}", pane, prepared.error().message);
                t->fail(QString::fromStdString(prepared.error().message));
                return;
            }
            st::sessions::LaunchPlan plan = std::move(prepared).value();
            for (const auto& w : plan.warnings) {
                t->note(QString::fromStdString(w), 33);
            }
            if (!plan.title.empty() && p->title.empty()) {
                p->title = plan.title;
                emit tabAppearanceChanged(p->tab);
            }
            if (plan.local) {
                if (const auto it = m_origins.find(pane); it != m_origins.end()) {
                    it->second.workingDirectory.clear();
                }
                t->startLocal(*plan.local);
            } else if (plan.ssh) {
                {
                    std::vector<std::pair<st::security::SecureString, st::security::SecureString>> hopSecrets;
                    for (std::size_t i = 0; i < plan.hopPasswords.size(); ++i) {
                        hopSecrets.emplace_back(std::move(plan.hopPasswords[i]), std::move(plan.hopPassphrases[i]));
                    }
                    t->startSsh(*plan.ssh, hostKeys(), std::move(plan.password), std::move(plan.passphrase),
                                questionPlace(pane), std::move(hopSecrets));
                }
            } else {
                startPhase10(*t, plan.telnet, plan.raw, plan.serial);
            }
            break;
        }
        case PaneKind::LocalShell: launchLocalPane(pane, *t, QString::fromStdString(p->localSpec)); break;
        case PaneKind::Unsaved: {
            const auto it = m_origins.find(pane);
            if (it != m_origins.end() && it->second.ssh) {
                // Quick Connect has no saved terminal type: the pane's profile decides TERM.
                st::ssh::SshSessionConfig adHoc = *it->second.ssh;
                adHoc.terminalType = t->profile().terminalType;
                t->startSsh(adHoc, hostKeys(), {}, {}, questionPlace(pane));
            } else if (it != m_origins.end() && (it->second.telnet || it->second.raw || it->second.serial)) {
                startPhase10(*t, it->second.telnet, it->second.raw, it->second.serial);
            } else {
                t->startLoopback();
            }
            break;
        }
    }
}

void WorkspaceController::pumpQueue() {
    if (m_pumping || m_shuttingDown) {
        return;
    }
    m_pumping = true;
    while (!m_queue.empty() && connectingCount() < std::max(1, m_policy.maxConcurrentConnects)) {
        const PaneId id = m_queue.front();
        m_queue.pop_front();
        const ActiveTerminal* t = terminal(id);
        if (t != nullptr && t->status() == PaneStatus::Queued) {
            launchNow(id);
        }
    }
    m_pumping = false;
}

LogonRunner* WorkspaceController::logonRunner(PaneId pane) const {
    const auto it = m_logon.find(pane);
    return it == m_logon.end() ? nullptr : it->second.get();
}

void WorkspaceController::startLogonActions(PaneId pane) {
    const Pane* p = m_ws.pane(pane);
    ActiveTerminal* t = terminal(pane);
    if (p == nullptr || t == nullptr || p->kind != PaneKind::Saved || m_manager == nullptr || t->transport() == nullptr) {
        return;
    }
    auto s = m_manager->getSession(p->savedSessionId);
    if (!s.ok() || st::sessions::logonActionsOf(s.value()).empty()) {
        return;
    }
    const std::string sessionId = p->savedSessionId;
    auto* manager = m_manager;
    auto runner = std::make_unique<LogonRunner>(st::sessions::logonActionsOf(s.value()), [manager, sessionId]() -> std::optional<st::security::SecureString> {
        auto loaded = manager->loadSecret(sessionId);  // read when the step runs; never kept by the runner
        if (!loaded.ok() || !loaded.value().secret) return std::nullopt;
        return std::move(*loaded.value().secret);
    });
    LogonRunner* raw = runner.get();
    const auto& actions = st::sessions::logonActionsOf(s.value());
    const bool sendsSecret = std::any_of(actions.begin(), actions.end(), [](const auto& a) {
        return a.sendKind == st::sessions::LogonSendKind::SavedSecret;
    });
    if (sendsSecret && st::sessions::isUnencrypted(s.value().protocol)) {
        // Warn before a saved secret crosses the network in clear text; declining stops the script and sends nothing.
        const QString name = QString::fromStdString(s.value().name);
        const QString connection = QStringLiteral("%1 to %2").arg(QString::fromLatin1(st::sessions::displayName(s.value().protocol)),
                                                                   QString::fromStdString(st::sessions::endpointOf(s.value())));
        raw->setSecretGate([this, pane, name, connection] { return confirmCleartextSecret(pane, name, connection); });
    }
    // The script writes to this pane's own session only, never through the broadcast router.
    connect(raw, &LogonRunner::sendRequested, t->session(), &st::terminal::TerminalSession::sendBytes);
    connect(t->transport(), &st::terminal::TerminalTransport::dataReceived, raw, &LogonRunner::feed);
    connect(raw, &LogonRunner::changed, this, [this, pane] { emit logonStateChanged(pane); });
    connect(raw, &LogonRunner::finished, this, [this, pane](LogonRunner::State state, const QString& message) {
        if (ActiveTerminal* term = terminal(pane); term != nullptr && state != LogonRunner::State::Done) {
            term->note(QStringLiteral("[%1]").arg(message), 33);
        }
    });
    m_logon[pane] = std::move(runner);
    raw->start();
    emit logonStateChanged(pane);
}

GateAnswer WorkspaceController::confirmCleartextSecret(PaneId pane, const QString& name, const QString& connection) {
    if (isLocked(pane)) return GateAnswer::later();
    if (m_confirmCleartextSecret) return m_confirmCleartextSecret(name, connection);
    QMessageBox box(QMessageBox::Warning, tr("Send the saved password unencrypted?"),
                    tr("\"%1\" is about to send its saved password over %2.\n\n"
                       "This connection is not encrypted: anyone on the network path can read the password.")
                        .arg(name, connection),
                    QMessageBox::NoButton, dialogParentFor(pane));
    auto* send = box.addButton(tr("Send it"), QMessageBox::AcceptRole);
    auto* keep = box.addButton(tr("Don't send"), QMessageBox::RejectRole);
    box.setDefaultButton(keep);
    if (!askUnlessLocked(box, questionPlace(pane))) return GateAnswer::later();
    return box.clickedButton() == send;
}

DialogParent WorkspaceController::questionPlace(PaneId pane) {
    const QPointer<WorkspaceController> self(this);
    return {[self, pane]() -> QWidget* { return self ? self->dialogParentFor(pane) : nullptr; }, [self, pane] { return self && self->isLocked(pane); }};
}

void WorkspaceController::holdQuestion(PaneId pane) {
    ActiveTerminal* t = terminal(pane);
    if (t == nullptr || m_shuttingDown) return;
    ST_INFO("workspace", "pane {} needs an answer while it is locked: the attempt ends, nothing was accepted or sent", pane);
    m_heldPanes.insert(pane);
    t->note(tr("[The server asked for an answer while it was locked. Nothing was accepted or sent; it connects again after unlocking.]"), 33);
    t->requestShutdown();
    retryHeld(pane);
}

void WorkspaceController::retryHeld(PaneId pane) {
    const ActiveTerminal* t = terminal(pane);
    if (m_heldPanes.count(pane) == 0 || t == nullptr || m_shuttingDown || isLocked(pane)) return;
    // The old attempt is still ending: its last status comes back here.
    if (isConnecting(t->status()) || isLive(t->status()) || t->status() == PaneStatus::Disconnecting || t->status() == PaneStatus::Queued) return;
    m_heldPanes.erase(pane);
    ST_INFO("workspace", "pane {} connects again after unlocking", pane);
    launch(pane);  // in the same terminal, like an automatic reconnect
}

// ------------------------------------------------------------------------------------------------------ macros

MacroRunner* WorkspaceController::macroRunner(PaneId pane) const {
    const auto it = m_macros.find(pane);
    return it == m_macros.end() ? nullptr : it->second.get();
}

void WorkspaceController::cancelMacro(PaneId pane, const QString& why) {
    MacroRunner* r = macroRunner(pane);
    if (r == nullptr || !r->running()) return;
    if (ActiveTerminal* t = terminal(pane)) t->sendQueue()->cancel(r);
    r->cancel(why);
}

int WorkspaceController::windowNumber(WindowId window) const {
    int n = 0;
    for (const auto& w : m_ws.windows()) {
        ++n;
        if (w.id == window) return n;
    }
    return 0;
}

std::vector<std::pair<PaneId, QString>> WorkspaceController::livePanes() const {
    std::vector<std::pair<PaneId, QString>> out;
    for (const auto& tab : m_ws.tabs()) {
        const auto panes = m_ws.paneOrder(tab->id);
        int n = 0;
        for (PaneId id : panes) {
            ++n;
            const Pane* p = m_ws.pane(id);
            const ActiveTerminal* t = terminal(id);
            if (p == nullptr || t == nullptr || !isLive(p->status) || isLocked(id)) continue;
            QString title = tabTitle(tab->id);
            if (panes.size() > 1) title = tr("%1 (pane %2 of \"%3\")").arg(paneName(id)).arg(n).arg(title);
            if (m_ws.windows().size() > 1) title += tr(" - window %1").arg(windowNumber(tab->window));
            out.emplace_back(id, title);
        }
    }
    return out;
}

QString WorkspaceController::paneName(PaneId pane) const {
    const auto info = m_paneInfo.find(pane);
    if (info != m_paneInfo.end() && !info->second.name.isEmpty()) return info->second.name;
    const Pane* p = m_ws.pane(pane);
    if (p == nullptr) return {};
    if (isOutputHidden(pane)) return paneTarget(pane).isEmpty() ? tr("Session") : paneTarget(pane);  // the title comes from the program
    return p->title.empty() ? tabTitle(p->tab) : QString::fromStdString(p->title);
}

QString WorkspaceController::paneTarget(PaneId pane) const {
    const Pane* p = m_ws.pane(pane);
    if (p == nullptr) return {};
    if (p->kind == PaneKind::Scratchpad) return QString::fromStdString(p->localSpec);
    if (p->kind == PaneKind::LocalShell) return p->localSpec.empty() ? tr("local shell") : QString::fromStdString(p->localSpec);
    if (const auto info = m_paneInfo.find(pane); info != m_paneInfo.end() && !info->second.target.isEmpty()) return info->second.target;
    const auto origin = m_origins.find(pane);
    if (origin == m_origins.end()) return {};
    st::sessions::SavedSession s;  // the same text as for a saved session
    if (const auto& c = origin->second.ssh) {
        s.protocol = st::sessions::Protocol::Ssh;
        s.ssh.host = c->host;
        s.ssh.port = c->port;
        s.ssh.username = c->username;
    } else if (const auto& t = origin->second.telnet) {
        s.protocol = st::sessions::Protocol::Telnet;
        s.telnet.host = t->endpoint.host;
        s.telnet.port = t->endpoint.port;
    } else if (const auto& r = origin->second.raw) {
        s.protocol = st::sessions::Protocol::RawTcp;
        s.raw.host = r->endpoint.host;
        s.raw.port = r->endpoint.port;
    } else if (const auto& c2 = origin->second.serial) {
        return QStringLiteral("%1 %2").arg(QString::fromStdString(c2->port)).arg(c2->baudRate);
    } else {
        return {};
    }
    return QString::fromStdString(st::sessions::endpointOf(s));
}

qint64 WorkspaceController::connectedSeconds(PaneId pane) const {
    const auto info = m_paneInfo.find(pane);
    if (info == m_paneInfo.end() || info->second.connectedAt < 0) return -1;
    return ((info->second.endedAt >= 0 ? info->second.endedAt : monotonicMs()) - info->second.connectedAt) / 1000;
}

bool WorkspaceController::canDisconnect(PaneId pane) const {
    const ActiveTerminal* t = terminal(pane);
    if (t == nullptr || m_shuttingDown || isLocked(pane)) return false;
    if (isLive(t->status()) || isConnecting(t->status()) || t->status() == PaneStatus::Queued) return true;
    const ReconnectScheduler* s = reconnectScheduler(pane);
    return s != nullptr && (s->phase() == ReconnectScheduler::Phase::Waiting || s->phase() == ReconnectScheduler::Phase::Asking);
}

void WorkspaceController::disconnectPane(PaneId pane) {
    if (!canDisconnect(pane)) return;
    ST_INFO("workspace", "pane {} disconnected by the user", pane);
    if (ReconnectScheduler* s = reconnectScheduler(pane)) s->cancel();  // a waiting retry, or an attempt that is running
    ActiveTerminal* t = terminal(pane);
    if (t == nullptr) return;
    std::erase(m_queue, pane);
    std::erase(m_restoreQueue, pane);
    if (t->status() == PaneStatus::Queued) t->fail(tr("Disconnected before it was connected."));
    else if (isLive(t->status()) || isConnecting(t->status())) t->requestShutdown();
}

int WorkspaceController::runMacro(const st::sessions::Macro& macro, const std::vector<PaneId>& targets, QStringList* refused) {
    int started = 0;
    for (PaneId pane : targets) {
        const Pane* p = m_ws.pane(pane);
        ActiveTerminal* t = terminal(pane);
        auto refuse = [&](const QString& why) {
            if (refused != nullptr) refused->push_back(why);
        };
        if (p != nullptr && isLocked(pane)) {
            refuse(tr("%1: locked").arg(tabTitle(p->tab)));
            continue;
        }
        if (p == nullptr || t == nullptr || !isLive(p->status) || t->transport() == nullptr) {
            refuse(tr("%1: not connected").arg(p != nullptr ? tabTitle(p->tab) : tr("pane")));
            continue;
        }
        if (t->session()->inputBlocked()) {
            refuse(tr("%1: a file transfer is running").arg(tabTitle(p->tab)));
            continue;
        }
        if (MacroRunner* old = macroRunner(pane); old != nullptr && old->running()) {
            refuse(tr("%1: macro \"%2\" is still running").arg(tabTitle(p->tab), old->name()));
            continue;
        }
        QPointer<st::terminal::TerminalSession> session(t->session());
        MacroRunner::Sink sink;
        // Through the pane's queue like everything that is not typed: paced, and stopped by its rules.
        const QPointer<ActiveTerminal> term(t);
        sink.encode = [session](const st::term::KeyEvent& e) {
            const std::string bytes = session ? st::term::encodeKey(e, session->terminal().inputModes()) : std::string();
            return QByteArray(bytes.data(), static_cast<qsizetype>(bytes.size()));
        };
        sink.queue = [term, pacing = sendPacing(pane), what = tr("the macro \"%1\"").arg(QString::fromStdString(macro.name))](
                         const void* owner, const QByteArray& bytes, bool secret, std::function<void(bool, const QString&)> done) {
            if (!term) return;
            SendQueue::Job job;
            job.what = what;
            job.bytes = QByteArray(bytes.constData(), bytes.size());  // its own copy: the queue wipes it, the macro wipes its own
            job.pacing = pacing;
            job.secret = secret;
            job.quiet = true;  // the macro's bar says what happens
            job.owner = owner;
            job.done = [done](const SendQueue::Outcome& o) { done(o.complete, o.reason); };
            QString why;
            if (!term->sendQueue()->send(std::move(job), &why)) done(false, why);
        };
        sink.blocked = [session] { return session.isNull() || session->inputBlocked(); };
        if (p->kind == PaneKind::Saved && m_manager != nullptr) {
            // A credential step sends this pane's own saved secret: read when the step runs, never kept.
            const std::string sessionId = p->savedSessionId;
            auto* manager = m_manager;
            sink.secret = [manager, sessionId]() -> std::optional<st::security::SecureString> {
                auto loaded = manager->loadSecret(sessionId);
                if (!loaded.ok() || !loaded.value().secret) return std::nullopt;
                return std::move(*loaded.value().secret);
            };
            if (auto s = m_manager->getSession(sessionId); s.ok() && st::sessions::isUnencrypted(s.value().protocol)) {
                const QString name = QString::fromStdString(s.value().name);
                const QString connection = QStringLiteral("%1 to %2").arg(QString::fromLatin1(st::sessions::displayName(s.value().protocol)),
                                                                           QString::fromStdString(st::sessions::endpointOf(s.value())));
                sink.secretGate = [this, pane, name, connection] { return confirmCleartextSecret(pane, name, connection).yes(); };  // a lock stops the macro
            }
        }
        auto runner = std::make_unique<MacroRunner>(macro, std::move(sink));
        MacroRunner* raw = runner.get();
        connect(t->transport(), &st::terminal::TerminalTransport::dataReceived, raw, &MacroRunner::feed);
        connect(raw, &MacroRunner::changed, this, [this, pane] { emit macroStateChanged(pane); });
        connect(raw, &MacroRunner::finished, this, [this, pane](MacroRunner::State state, const QString& message) {
            if (ActiveTerminal* term = terminal(pane); term != nullptr && state != MacroRunner::State::Done) {
                term->note(QStringLiteral("[%1]").arg(message), 33);
            }
        });
        if (auto it = m_macros.find(pane); it != m_macros.end()) {
            it->second.release()->deleteLater();
            m_macros.erase(it);
        }
        m_macros[pane] = std::move(runner);
        ++started;
        emit macroStateChanged(pane);
        raw->start();
    }
    return started;
}

int WorkspaceController::sendButtonText(const QString& text, bool appendEnter, const std::vector<PaneId>& targets, QStringList* refused) {
    const SendReport report = sendText(appendEnter ? text + QLatin1Char('\r') : text, tr("a button's text"), targets);
    if (refused != nullptr) *refused += report.refused;
    return report.sent;
}

bool WorkspaceController::sendFile(PaneId pane, const QString& path, const FileSendOptions& options) {
    ActiveTerminal* t = terminal(pane);
    if (t == nullptr || refuse(pane)) return false;
    if (options.binary && t->atSecretPrompt()) {  // a text file waits until it is answered; bytes have no lines to wait between
        emit message(tr("Not sent: the session asks for a password or a code."));
        return false;
    }
    SendQueue::Job job;
    job.what = tr("\"%1\"").arg(QFileInfo(path).fileName());
    job.source = std::make_unique<FileSource>(path, options.binary, options.lineEnd);
    job.pacing = options.pacing;
    job.binary = options.binary;
    job.verbatim = options.lineEnd != FileLineEnd::Enter;  // chosen by the user; Enter is what the session sends for it
    job.answersPrompt = false;
    QString why;
    if (t->sendQueue()->send(std::move(job), &why)) return true;
    emit message(tr("Not sent: %1.").arg(why));
    return false;
}

bool WorkspaceController::startCapture(PaneId pane, const QString& path, bool plain) {
    const Pane* p = m_ws.pane(pane);
    ActiveTerminal* t = terminal(pane);
    if (p == nullptr || t == nullptr || refuse(pane) || !isLive(p->status) || t->capturing()) return false;
    ST_INFO("workspace", "pane {}: receiving into a file", pane);
    t->startCapture(path, plain);
    return true;
}

void WorkspaceController::stopCapture(PaneId pane) {
    if (ActiveTerminal* t = terminal(pane); t != nullptr && !refuse(pane)) t->stopCapture();
}

bool WorkspaceController::canSendTo(PaneId pane) const {
    const Pane* p = m_ws.pane(pane);
    const ActiveTerminal* t = terminal(pane);
    return p != nullptr && t != nullptr && isLive(p->status) && !isLocked(pane) && !t->session()->inputBlocked();
}

std::vector<PaneId> WorkspaceController::visiblePanes() const {
    std::vector<PaneId> out;
    for (const auto& w : m_ws.windows()) {
        const TabId tab = m_ws.activeTabId(w.id);
        if (tab == kNoId || m_hiddenWindows.count(w.id) != 0) continue;
        for (const PaneId pane : m_ws.paneOrder(tab)) {
            if (canSendTo(pane)) out.push_back(pane);
        }
    }
    return out;
}

WorkspaceController::SendReport WorkspaceController::sendText(const QString& text, const QString& what, const std::vector<PaneId>& targets) {
    SendReport report;
    const std::string encoded = st::term::encodePaste(text.toStdString(), false);
    const QByteArray bytes(encoded.data(), static_cast<qsizetype>(encoded.size()));
    for (const PaneId pane : targets) {
        const Pane* p = m_ws.pane(pane);
        ActiveTerminal* t = terminal(pane);
        const auto refuse = [&](const QString& why) { report.refused.push_back(QStringLiteral("%1: %2").arg(p != nullptr ? tabTitle(p->tab) : tr("pane"), why)); };
        if (p != nullptr && isLocked(pane)) {
            refuse(tr("locked"));
            continue;
        }
        if (p == nullptr || t == nullptr || !isLive(p->status)) {
            refuse(tr("not connected"));
            continue;
        }
        if (t->session()->inputBlocked()) {
            refuse(tr("a file transfer is running"));
            continue;
        }
        report.atSecretPrompt = t->atSecretPrompt() || report.atSecretPrompt;
        SendQueue::Job job;
        job.what = what;
        job.bytes = bytes;
        job.pacing = sendPacing(pane);
        job.answersPrompt = targets.size() == 1;  // sent to several, it is nobody's answer to a password prompt
        QString why;
        if (!t->sendQueue()->send(std::move(job), &why)) {
            refuse(why);
            continue;
        }
        ++report.sent;
    }
    return report;
}

void WorkspaceController::routeKeysTo(PaneId front, const std::vector<PaneId>& targets, const QByteArray& bytes) {
    std::vector<ActiveTerminal*> to;
    bool secret = false;
    for (const PaneId id : targets) {
        if (!canSendTo(id)) continue;
        to.push_back(terminal(id));
        secret = to.back()->atSecretPrompt() || secret;
    }
    if (secret && to.size() > 1) {
        emit broadcastInputSuppressed(tr("Keys go to one session only: a pane appears to be asking for a password or verification code."));
        std::erase_if(to, [front](const ActiveTerminal* t) { return t->paneId() != front; });
    }
    for (ActiveTerminal* t : to) t->sendTyped(bytes);
}

bool WorkspaceController::startRecording(PaneId pane) {
    const Pane* p = m_ws.pane(pane);
    if (m_recorder || p == nullptr || terminal(pane) == nullptr || !isLive(p->status) || refuse(pane)) return false;
    m_recorder = std::make_unique<MacroRecorder>();
    m_recordingPane = pane;
    ST_INFO("macro", "recording typed input of pane {}", pane);
    emit recordingChanged(true, pane);
    return true;
}

std::optional<RecordedMacro> WorkspaceController::stopRecording() {
    if (!m_recorder) return std::nullopt;
    RecordedMacro r;
    r.steps = m_recorder->steps();
    r.skippedSecretInputs = m_recorder->skippedSecretInputs();
    r.unknownKeys = m_recorder->unknownKeys();
    r.full = m_recorder->full();
    const PaneId pane = m_recordingPane.value_or(PaneId{});
    if (m_recordingPane) {
        if (const Pane* p = m_ws.pane(*m_recordingPane); p != nullptr && p->kind == PaneKind::Saved) r.sessionId = p->savedSessionId;
    }
    m_recorder.reset();
    m_recordingPane.reset();
    ST_INFO("macro", "recording stopped: {} step(s), {} input(s) at secret prompts left out", r.steps.size(), r.skippedSecretInputs);
    emit recordingChanged(false, pane);
    return r;
}

std::optional<RecordedMacro> WorkspaceController::takeLockedRecording() {
    if (!m_lockedRecording || isLocked(m_lockedRecordingPane)) return std::nullopt;
    return std::exchange(m_lockedRecording, std::nullopt);
}

ReconnectScheduler* WorkspaceController::reconnectScheduler(PaneId pane) const {
    const auto it = m_reconnect.find(pane);
    return it == m_reconnect.end() ? nullptr : it->second.get();
}

std::optional<st::ssh::ReconnectSettings> WorkspaceController::reconnectSettingsFor(PaneId pane) const {
    const Pane* p = m_ws.pane(pane);
    if (p == nullptr || p->kind != PaneKind::Saved || m_manager == nullptr) {
        return std::nullopt;  // Quick Connect and local shells never reconnect on their own
    }
    auto s = m_manager->getSession(p->savedSessionId);
    const auto policy = s.ok() ? st::sessions::reconnectPolicyOf(s.value()) : std::nullopt;
    if (!policy) {
        return std::nullopt;
    }
    st::ssh::ReconnectSettings settings = m_reconnectTiming;
    settings.mode = policy->mode;
    settings.maxAttempts = policy->maxAttempts;
    return settings;
}

void WorkspaceController::onConnectionEnded(PaneId pane, const st::ssh::ConnectionEnd& end, const QString& reason) {
    if (m_shuttingDown) {
        return;
    }
    if (m_heldPanes.count(pane) != 0) {  // it waits for the unlock: no attempts behind the lock, each would need the same answer
        if (m_reconnect.erase(pane) > 0) emit reconnectStateChanged(pane);
        return;
    }
    auto it = m_reconnect.find(pane);
    const auto settings = reconnectSettingsFor(pane);  // re-read: an edit of the saved session applies to the next end
    if (!settings || settings->mode == st::ssh::ReconnectMode::Off) {
        if (it != m_reconnect.end()) {
            m_reconnect.erase(it);
            emit reconnectStateChanged(pane);
        }
        return;
    }
    if (it == m_reconnect.end()) {
        auto scheduler = std::make_unique<ReconnectScheduler>(*settings, this, m_reconnectSeed);
        connect(scheduler.get(), &ReconnectScheduler::attemptRequested, this, [this, pane] { reconnectInPlace(pane); });
        connect(scheduler.get(), &ReconnectScheduler::cancelled, this, [this, pane] {
            if (ActiveTerminal* t = terminal(pane); t != nullptr && (isConnecting(t->status()) || t->status() == PaneStatus::Queued)) {
                m_queue.erase(std::remove(m_queue.begin(), m_queue.end(), pane), m_queue.end());
                t->requestShutdown();
                if (t->status() == PaneStatus::Queued) {
                    t->fail(tr("Reconnect cancelled."));
                }
            }
        });
        connect(scheduler.get(), &ReconnectScheduler::changed, this, [this, pane] { emit reconnectStateChanged(pane); });
        it = m_reconnect.emplace(pane, std::move(scheduler)).first;
    } else if (it->second->settings().mode != settings->mode || it->second->maxAttempts() != settings->maxAttempts) {
        it->second->setSettings(*settings);
    }
    it->second->connectionEnded(end, reason);
    if (ActiveTerminal* t = terminal(pane); t != nullptr && it->second->phase() == ReconnectScheduler::Phase::Stopped) {
        t->note(QStringLiteral("[%1]").arg(it->second->stopReason()), 33);
    }
    emit reconnectStateChanged(pane);
}

void WorkspaceController::reconnectInPlace(PaneId pane) {
    Pane* p = m_ws.pane(pane);
    ActiveTerminal* t = terminal(pane);
    ReconnectScheduler* s = reconnectScheduler(pane);
    if (p == nullptr || t == nullptr || m_shuttingDown) {
        return;
    }
    ST_INFO("workspace", "automatic reconnect of pane {} (attempt {})", pane, s != nullptr ? s->attempt() : 0);
    if (s != nullptr) {
        t->note(tr("[Reconnecting, attempt %1 of %2]").arg(s->attempt()).arg(s->maxAttempts()), 33);
    }
    launch(pane);  // through the connect queue; launchNow() starts SSH again in the same terminal
}

bool WorkspaceController::canReconnect(PaneId pane) const {
    const Pane* p = m_ws.pane(pane);
    if (p == nullptr || terminal(pane) == nullptr || m_shuttingDown || isLocked(pane)) {
        return false;
    }
    if (p->kind != PaneKind::Unsaved) {
        return true;
    }
    const auto it = m_origins.find(pane);
    return it != m_origins.end() && (it->second.ssh || it->second.telnet || it->second.raw || it->second.serial);
}

void WorkspaceController::setBroadcastMode(BroadcastMode mode) {
    if (mode == BroadcastMode::SelectedPanes && m_broadcastPanes.empty()) mode = BroadcastMode::Disabled;
    if (m_broadcastMode == mode) return;
    m_broadcastMode = mode;
    emit broadcastModeChanged(mode);
}

void WorkspaceController::setBroadcastPanes(std::vector<PaneId> panes) {
    m_broadcastPanes.clear();
    for (PaneId pane : panes) {
        if (m_ws.pane(pane) != nullptr && terminal(pane) != nullptr) m_broadcastPanes.insert(pane);
    }
    if (m_broadcastPanes.empty() && m_broadcastMode == BroadcastMode::SelectedPanes) setBroadcastMode(BroadcastMode::Disabled);
}

std::vector<PaneId> WorkspaceController::broadcastPanes() const {
    return {m_broadcastPanes.begin(), m_broadcastPanes.end()};
}

std::vector<PaneId> WorkspaceController::broadcastTargets(PaneId source) const {
    std::vector<PaneId> targets;
    const WindowId window = m_ws.windowOfPane(source);
    switch (m_broadcastMode) {
        case BroadcastMode::Disabled: targets.push_back(source); break;
        case BroadcastMode::ActivePane: targets.push_back(m_ws.activePane(window)); break;
        case BroadcastMode::SelectedPanes:
            targets.assign(m_broadcastPanes.begin(), m_broadcastPanes.end());
            targets.push_back(source);
            break;
        case BroadcastMode::EntireWorkspace:
        case BroadcastMode::AllWindows:
            for (const auto& tab : m_ws.tabs()) {
                if (m_broadcastMode == BroadcastMode::EntireWorkspace && tab->window != window) continue;
                const auto panes = m_ws.paneOrder(tab->id);
                targets.insert(targets.end(), panes.begin(), panes.end());
            }
            break;
    }
    std::unordered_set<PaneId> unique;
    targets.erase(std::remove_if(targets.begin(), targets.end(), [&](PaneId id) { return isLocked(id) || !unique.insert(id).second; }), targets.end());
    return targets;
}

void WorkspaceController::routeKeyboardInput(PaneId source, const QByteArray& bytes) {
    if (bytes.isEmpty() || refuse(source)) return;
    ActiveTerminal* sourceTerminal = terminal(source);
    const Pane* sourcePane = m_ws.pane(source);
    if (sourceTerminal == nullptr || sourcePane == nullptr || !isLive(sourcePane->status)) return;
    const bool sourceSecret = secretInputNow(*sourceTerminal);
    if (m_recorder && m_recordingPane == source && !sourceTerminal->session()->inputBlocked()) {
        // Checked per input: what is typed while a password or code prompt is being answered never reaches the
        // recorder's steps.
        m_recorder->typed(bytes, sourceSecret);
    }
    const std::vector<PaneId> targets = broadcastTargets(source);
    if (m_broadcastMode != BroadcastMode::Disabled) {
        for (PaneId id : targets) {
            ActiveTerminal* target = terminal(id);
            const Pane* pane = m_ws.pane(id);
            if (target != nullptr && pane != nullptr && isLive(pane->status) && (sourceSecret || secretInputNow(*target))) {
                emit broadcastInputSuppressed(tr("Broadcast suspended: a pane appears to be asking for a password or verification code."));
                sourceTerminal->sendTyped(bytes);
                return;
            }
        }
    }
    for (PaneId id : targets) {
        ActiveTerminal* target = terminal(id);
        const Pane* pane = m_ws.pane(id);
        if (target != nullptr && pane != nullptr && isLive(pane->status) && !target->session()->inputBlocked()) {
            target->sendTyped(bytes);
        }
    }
}

st::sessions::SendPacing WorkspaceController::sendPacing(PaneId pane) const {
    const Pane* p = m_ws.pane(pane);
    if (p == nullptr || m_manager == nullptr) return {};
    if (p->kind == PaneKind::Saved) {
        if (auto s = m_manager->getSession(p->savedSessionId); s.ok()) return s.value().sendPacing;
    }
    const auto defaults = m_manager->defaultSession();  // Quick Connect and local shells
    return defaults.ok() ? defaults.value().sendPacing : st::sessions::SendPacing{};
}

st::sessions::AntiIdle WorkspaceController::antiIdle(PaneId pane) const {
    const Pane* p = m_ws.pane(pane);
    if (p == nullptr || m_manager == nullptr) return {};
    if (p->kind == PaneKind::Saved) {
        if (auto s = m_manager->getSession(p->savedSessionId); s.ok()) return s.value().antiIdle;
    }
    const auto defaults = m_manager->defaultSession();
    return defaults.ok() ? defaults.value().antiIdle : st::sessions::AntiIdle{};
}

void WorkspaceController::pasteInto(PaneId pane, const QString& text, bool answersPrompt) {
    ActiveTerminal* t = terminal(pane);
    if (t == nullptr) return;
    SendQueue::Job job;
    job.what = tr("a paste");
    job.pacing = sendPacing(pane);
    // With a delay without the bracketed-paste marks (docs/terminal/send-queue.md, "Pacing").
    const bool bracketed = job.pacing.immediate() && t->session()->terminal().mode(st::term::Mode::BracketedPaste);
    const std::string bytes = st::term::encodePaste(text.toStdString(), bracketed);
    job.bytes = QByteArray(bytes.data(), static_cast<qsizetype>(bytes.size()));
    job.answersPrompt = answersPrompt;
    QString why;
    if (!t->sendQueue()->send(std::move(job), &why)) emit message(tr("Not sent: %1.").arg(why));
}

void WorkspaceController::routePasteInput(PaneId source, const QString& text) {
    if (text.isEmpty() || refuse(source)) return;
    ActiveTerminal* sourceTerminal = terminal(source);
    const Pane* sourcePane = m_ws.pane(source);
    if (sourceTerminal == nullptr || sourcePane == nullptr || !isLive(sourcePane->status)) return;
    const bool sourceSecret = secretInputNow(*sourceTerminal);
    if (m_recorder && m_recordingPane == source && !sourceTerminal->session()->inputBlocked()) {
        m_recorder->pasted(text, sourceSecret);
    }
    const std::vector<PaneId> targets = broadcastTargets(source);
    if (m_broadcastMode != BroadcastMode::Disabled) {
        for (PaneId id : targets) {
            ActiveTerminal* target = terminal(id);
            const Pane* pane = m_ws.pane(id);
            if (target != nullptr && pane != nullptr && isLive(pane->status) && (sourceSecret || secretInputNow(*target))) {
                emit broadcastInputSuppressed(tr("Broadcast suspended: a pane appears to be asking for a password or verification code."));
                pasteInto(source, text, true);
                return;
            }
        }
    }
    for (PaneId id : targets) {
        ActiveTerminal* target = terminal(id);
        const Pane* pane = m_ws.pane(id);
        if (target != nullptr && pane != nullptr && isLive(pane->status) && !target->session()->inputBlocked()) {
            pasteInto(id, text, id == source);
        }
    }
}

bool WorkspaceController::reconnect(PaneId pane) {
    if (!canReconnect(pane)) {
        return false;
    }
    Pane* p = m_ws.pane(pane);
    const TabId tab = p->tab;
    ST_INFO("workspace", "manual reconnect of pane {}", pane);
    // The old runtime session is stopped and replaced; the saved session is re-read, so edits apply to the new one.
    destroyTerminal(pane);
    p->status = PaneStatus::Idle;
    createTerminalFor(pane);
    emit layoutChanged(tab);
    emit tabAppearanceChanged(tab);
    if (m_ws.activePane() == pane) {
        emit activePaneChanged(tab, pane);
    }
    launch(pane);
    return true;
}

// --------------------------------------------------- windows and moving

std::optional<WindowId> WorkspaceController::openWindow() {
    if (m_shuttingDown) return std::nullopt;
    if (m_allLock.lock) {
        emit errorOccurred(tr("All windows are locked."));
        return std::nullopt;
    }
    syncViewed();
    const auto id = m_ws.addWindow();
    if (!id) return std::nullopt;
    m_ws.setActiveWindow(*id);
    ST_INFO("workspace", "window {} opened", *id);
    emit windowOpened(*id);
    emit activeWindowChanged(*id);
    return id;
}

void WorkspaceController::closeWindow(WindowId window) {
    if (m_ws.window(window) == nullptr) return;
    if (windowLockScope(window) != LockScope::None) {
        emit errorOccurred(tr("The window is locked."));
        return;
    }
    closeAllTabs(window);
    if (m_ws.activeTabId(window) != kNoId) {  // locked sessions stay, and the window with them
        emit message(tr("The window stays open: a session in it is locked, or a scratchpad has changes."));
        return;
    }
    if (!m_ws.removeWindow(window)) return;  // the only window stays
    m_hiddenWindows.erase(window);
    m_windowLocks.erase(window);
    ST_INFO("workspace", "window {} closed", window);
    emit windowClosed(window);
    emit activeWindowChanged(m_ws.activeWindowId());
    markDirty();
}

void WorkspaceController::setActiveWindow(WindowId window) {
    if (m_ws.activeWindowId() == window || !m_ws.setActiveWindow(window)) return;
    emit activeWindowChanged(window);
    markDirty();
}

void WorkspaceController::setWindowVisible(WindowId window, bool visible) {
    if (m_ws.window(window) == nullptr) return;
    if (visible) {
        m_hiddenWindows.erase(window);
        if (const TabId tab = m_ws.activeTabId(window); tab != kNoId) markSeen(tab);
    } else {
        syncViewed();
        m_hiddenWindows.insert(window);
    }
}

// What every move has in common: the window that the tab or pane left closes when nothing is left in it.
void WorkspaceController::afterMove(WindowId from) {
    const WindowId to = m_ws.activeWindowId();
    if (from != to) {
        if (m_ws.activeTabId(from) == kNoId) closeWindow(from);
        else emitActive(from);
        m_ws.setActiveWindow(to);
    }
    emit activeWindowChanged(to);
    emitActive(to);
    markDirty();
}

namespace {
std::optional<std::size_t> position(std::optional<int> index) {
    return index ? std::optional<std::size_t>(static_cast<std::size_t>(std::max(0, *index))) : std::nullopt;
}
}  // namespace

bool WorkspaceController::moveTabToWindow(TabId tab, WindowId window, std::optional<int> index) {
    const Tab* t = m_ws.tab(tab);
    if (t == nullptr || m_shuttingDown || tabLocked(tab) || windowLockScope(window) != LockScope::None) {
        if (t != nullptr && !m_shuttingDown) emit errorOccurred(tr("A locked session cannot be moved."));
        return false;
    }
    const WindowId from = t->window;
    syncViewed();
    if (!m_ws.moveTabToWindow(tab, window, position(index))) return false;
    ST_INFO("workspace", "tab {} moved from window {} to window {}", tab, from, window);
    emit tabWindowChanged(tab, from, window);
    emit tabAppearanceChanged(tab);
    afterMove(from);
    return true;
}

bool WorkspaceController::moveTabToNewWindow(TabId tab) {
    const Tab* t = m_ws.tab(tab);
    if (t == nullptr || m_ws.windowTabs(t->window).size() < 2) return false;  // alone in its window: nothing would change
    if (tabLocked(tab)) {
        emit errorOccurred(tr("A locked session cannot be moved."));
        return false;
    }
    const auto window = openWindow();
    return window && moveTabToWindow(tab, *window);
}

bool WorkspaceController::movePaneToNewTab(PaneId pane, WindowId window, std::optional<int> index) {
    const WindowId from = m_ws.windowOfPane(pane);
    if (from == kNoId || m_shuttingDown || refuse(pane) || windowLockScope(window != kNoId ? window : from) != LockScope::None) return false;
    syncViewed();
    const auto move = m_ws.movePaneToNewTab(pane, window != kNoId ? window : from, position(index));
    if (!move) return false;
    ST_INFO("workspace", "pane {} moved to new tab {}", pane, move->to);
    // The new place first: the view takes the terminal over there before the old place is rebuilt or removed.
    emit tabAdded(move->to);
    if (move->fromClosed) {
        emit tabRemoved(move->from);
    } else {
        emit layoutChanged(move->from);
        emit tabAppearanceChanged(move->from);
    }
    emit tabAppearanceChanged(move->to);
    afterMove(from);
    return true;
}

bool WorkspaceController::movePaneToNewWindow(PaneId pane) {
    const Pane* p = m_ws.pane(pane);
    if (p == nullptr) return false;
    if (m_ws.paneOrder(p->tab).size() == 1) return moveTabToNewWindow(p->tab);
    const auto window = openWindow();
    return window && movePaneToNewTab(pane, *window);
}

bool WorkspaceController::movePaneNextTo(PaneId pane, PaneId target, SplitDirection direction, bool before) {
    const WindowId from = m_ws.windowOfPane(pane);
    if (from == kNoId || m_shuttingDown || pane == target || refuse(pane) || windowLockScope(m_ws.windowOfPane(target)) != LockScope::None) return false;
    syncViewed();
    const auto move = m_ws.movePaneNextTo(pane, target, direction, before);
    if (!move) {
        emit errorOccurred(tr("The pane cannot be split any further."));
        return false;
    }
    ST_INFO("workspace", "pane {} moved next to pane {} in tab {}", pane, target, move->to);
    emit layoutChanged(move->to);
    if (move->from != move->to) {
        if (move->fromClosed) {
            emit tabRemoved(move->from);
        } else {
            emit layoutChanged(move->from);
            emit tabAppearanceChanged(move->from);
        }
    }
    emit tabAppearanceChanged(move->to);
    afterMove(from);
    return true;
}

bool WorkspaceController::canClone(PaneId pane) const {
    const Pane* p = m_ws.pane(pane);
    if (p == nullptr || m_shuttingDown || isLocked(pane) || p->kind == PaneKind::Scratchpad) return false;
    if (p->kind != PaneKind::Unsaved) return true;
    const auto it = m_origins.find(pane);
    return it != m_origins.end() && (it->second.ssh || it->second.telnet || it->second.raw || it->second.serial);
}

std::optional<PaneId> WorkspaceController::clone(PaneId pane, CloneTo where) {
    if (!canClone(pane)) return std::nullopt;
    const Pane source = *m_ws.pane(pane);
    // A copy of the configuration. It never contained a secret, so the new connection asks for what was typed; the
    // diagnostic output recording belongs to the first connection (two would write the same file).
    Origin origin;
    if (const auto it = m_origins.find(pane); it != m_origins.end()) origin = it->second;
    if (origin.ssh) origin.ssh->recordOutputPath.clear();
    Pane seed;
    seed.kind = source.kind;
    seed.savedSessionId = source.savedSessionId;
    seed.localSpec = source.localSpec;
    seed.title = origin.ssh ? st::ssh::displayName(*origin.ssh) : source.title;
    if (source.kind == PaneKind::Saved) {
        auto saved = m_manager != nullptr ? std::optional(m_manager->getSession(source.savedSessionId)) : std::nullopt;
        if (!saved || !saved->ok()) {
            emit errorOccurred(tr("The saved session no longer exists."));
            return std::nullopt;
        }
        seed.title = saved->value().name;
    }
    setActiveWindow(m_ws.windowOfPane(pane));
    std::optional<WindowId> opened;
    Placement placement = Placement::NewTab;
    if (where == CloneTo::Split) {
        focusPane(pane);
        placement = Placement::NewPane;
    } else if (where == CloneTo::NewWindow) {
        opened = openWindow();
        if (!opened) return std::nullopt;
    }
    ST_INFO("workspace", "cloning pane {}", pane);
    const auto id = place(std::move(seed), placement, std::move(origin));
    if (id) launch(*id);
    else if (opened) closeWindow(*opened);
    return id;
}

// ----------------------------------------------------------------- marks

bool WorkspaceController::isViewed(PaneId pane) const {
    const Pane* p = m_ws.pane(pane);
    const Tab* t = p != nullptr ? m_ws.tab(p->tab) : nullptr;
    return t != nullptr && m_ws.activeTabId(t->window) == t->id && m_hiddenWindows.count(t->window) == 0;
}

// ---------------------------------------------------------------- locks

LockScope WorkspaceController::windowLockScope(WindowId window) const {
    if (m_allLock.lock) return LockScope::All;
    return m_windowLocks.count(window) != 0 ? LockScope::Window : LockScope::None;
}

bool WorkspaceController::isWindowOutputHidden(WindowId window) const {
    if (m_allLock.lock && m_allLock.hideOutput) return true;
    const auto it = m_windowLocks.find(window);
    return it != m_windowLocks.end() && it->second.hideOutput;
}

LockScope WorkspaceController::lockScope(PaneId pane) const {
    if (!hasLocks()) return LockScope::None;
    const LockScope outer = windowLockScope(m_ws.windowOfPane(pane));
    if (outer != LockScope::None) return outer;
    return m_paneLocks.count(pane) != 0 ? LockScope::Pane : LockScope::None;
}

bool WorkspaceController::isOutputHidden(PaneId pane) const {
    if (!hasLocks()) return false;
    const auto own = m_paneLocks.find(pane);
    return isWindowOutputHidden(m_ws.windowOfPane(pane)) || (own != m_paneLocks.end() && own->second.hideOutput);
}

bool WorkspaceController::tabLocked(TabId tab) const {
    if (!hasLocks()) return false;
    const auto panes = m_ws.paneOrder(tab);
    return std::any_of(panes.begin(), panes.end(), [this](PaneId p) { return isLocked(p); });
}

bool WorkspaceController::refuse(PaneId pane) {
    if (!isLocked(pane)) return false;
    emit message(tr("This session is locked."));
    return true;
}

void WorkspaceController::applyPaneLock(PaneId pane, const LockPtr& lock, bool hideOutput) {
    if (m_ws.pane(pane) == nullptr || m_paneLocks.count(pane) != 0) return;  // gone, or locked already: never replaced
    m_paneLocks[pane] = {lock, hideOutput};
    ST_INFO("lock", "pane {} locked", pane);
    updateLocks();
}

void WorkspaceController::applyWindowLock(WindowId window, const LockPtr& lock, bool hideOutput) {
    if (m_ws.window(window) == nullptr || m_windowLocks.count(window) != 0) return;
    m_windowLocks[window] = {lock, hideOutput};
    ST_INFO("lock", "window {} locked", window);
    updateLocks();
}

void WorkspaceController::applyLockAll(const LockPtr& lock, bool hideOutput) {
    if (m_allLock.lock) return;
    m_allLock = {lock, hideOutput};
    ST_INFO("lock", "all windows locked");
    updateLocks();
}

WorkspaceController::LockPtr WorkspaceController::lockFor(LockScope scope, std::uint64_t id) const {
    if (scope == LockScope::All) return m_allLock.lock;
    const auto& from = scope == LockScope::Window ? m_windowLocks : m_paneLocks;
    const auto it = from.find(id);
    return scope != LockScope::None && it != from.end() ? it->second.lock : nullptr;
}

void WorkspaceController::releaseLock(LockScope scope, std::uint64_t id, const LockPtr& lock) {
    if (lockFor(scope, id) != lock) return;
    if (scope == LockScope::All) m_allLock = {};
    else if (scope == LockScope::Window) m_windowLocks.erase(id);
    else m_paneLocks.erase(id);
    ST_INFO("lock", "unlocked ({})", scope == LockScope::All ? "all windows" : scope == LockScope::Window ? "a window" : "a pane");
    updateLocks();
}

void WorkspaceController::updateLocks() {
    for (const auto& [pane, term] : m_terminals) updateLock(pane);
    for (const auto& [pane, pad] : m_pads) updateLock(pane);
    emit locksChanged();
    LockWatch::instance().notify();  // open questions close, held ones are asked
    if (m_lockedRecording && !isLocked(m_lockedRecordingPane)) {
        QTimer::singleShot(0, this, [this] {
            if (m_lockedRecording && !isLocked(m_lockedRecordingPane)) emit recordingEndedByLock(m_lockedRecordingPane);
        });
    }
    for (const PaneId pane : std::vector<PaneId>(m_heldPanes.begin(), m_heldPanes.end())) retryHeld(pane);
    for (const auto& [pane, runner] : m_logon) {
        if (!runner->held() || isLocked(pane)) continue;
        QTimer::singleShot(0, this, [this, pane = pane] {
            if (LogonRunner* r = logonRunner(pane); r != nullptr && !isLocked(pane)) r->resume();
        });
    }
}

// Brings what belongs to the pane in line with its locks.
void WorkspaceController::updateLock(PaneId pane) {
    ActiveTerminal* t = terminal(pane);
    const Pane* p = m_ws.pane(pane);
    Scratchpad* pad = scratchpad(pane);
    if ((t == nullptr && pad == nullptr) || p == nullptr) return;
    const bool locked = isLocked(pane);
    const bool hidden = isOutputHidden(pane);
    if (pad != nullptr) pad->setLocked(locked, hidden);
    else t->view()->setLock(hidden ? TerminalView::Lock::Hidden : locked ? TerminalView::Lock::ReadOnly : TerminalView::Lock::None);
    if (t != nullptr) t->transfer()->setAutoDetect(m_transferAutoDetect && !locked);  // an offer would be a question over the locked pane
    if (locked) {
        cancelMacro(pane, tr("stopped: the session was locked."));
        if (t != nullptr) t->sendQueue()->stop(tr("the session was locked"));
        if (m_recordingPane == pane) {
            auto recorded = stopRecording();
            if (recorded && !recorded->steps.empty()) {  // kept in memory, offered after unlocking
                recorded->endedByLock = true;
                m_lockedRecording = std::move(recorded);
                m_lockedRecordingPane = pane;
            }
        }
    }
    auto& marks = m_activity[pane].marks;
    if (marks.locked != locked) {
        marks.locked = locked;
        emit paneMarksChanged(pane);
    }
    emit tabAppearanceChanged(p->tab);  // the title can have changed, too
}

PaneMarks WorkspaceController::marks(PaneId pane) const {
    const auto it = m_activity.find(pane);
    return it != m_activity.end() ? it->second.marks : PaneMarks{};
}

PaneMarks WorkspaceController::tabMarks(TabId tab) const {
    PaneMarks out;
    out.document = true;
    bool allIdle = true;
    int idle = 0;
    for (PaneId id : m_ws.paneOrder(tab)) {
        const PaneMarks m = marks(id);
        out.newOutput |= m.newOutput;
        out.locked |= m.locked;
        out.document = out.document && m.document;
        const Pane* p = m_ws.pane(id);
        if (p == nullptr || p->status != PaneStatus::Running) continue;
        allIdle = allIdle && m.idleMinutes > 0;
        idle = idle == 0 ? m.idleMinutes : std::min(idle, m.idleMinutes);
    }
    if (allIdle) out.idleMinutes = idle;
    return out;
}

void WorkspaceController::setIdleMinutes(int minutes) {
    m_idleMinutes = std::max(0, minutes);
    updateMarks(monotonicMs());
}

void WorkspaceController::markSeen(TabId tab) {
    const Tab* t = m_ws.tab(tab);
    if (t == nullptr || m_hiddenWindows.count(t->window) != 0) return;
    bool changed = false;
    for (PaneId id : m_ws.paneOrder(tab)) {
        const auto it = m_activity.find(id);
        if (it == m_activity.end() || !it->second.marks.newOutput) continue;
        it->second.marks.newOutput = false;
        changed = true;
        emit paneMarksChanged(id);
    }
    if (changed) emit tabAppearanceChanged(tab);
}

void WorkspaceController::syncViewed() {
    for (auto& [id, a] : m_activity) {
        const ActiveTerminal* t = terminal(id);
        if (t == nullptr || !isViewed(id)) continue;
        const quint64 bytes = t->session()->receivedBytes();
        if (bytes == a.bytes) continue;
        a.bytes = bytes;
        if (a.since >= 0) a.since = monotonicMs();
    }
}

void WorkspaceController::updateMarks(std::int64_t nowMs) {
    std::unordered_set<TabId> changed;
    for (auto& [id, a] : m_activity) {
        const ActiveTerminal* t = terminal(id);
        const Pane* p = m_ws.pane(id);
        if (t == nullptr || p == nullptr) continue;
        PaneMarks next = a.marks;
        const quint64 bytes = t->session()->receivedBytes();
        if (bytes != a.bytes) {
            a.bytes = bytes;
            if (a.since >= 0) a.since = nowMs;
            next.newOutput = !isViewed(id);
        }
        const std::int64_t quiet = a.since >= 0 ? (nowMs - a.since) / 60000 : 0;
        next.idleMinutes = m_idleMinutes > 0 && quiet >= m_idleMinutes ? static_cast<int>(quiet) : 0;
        if (next == a.marks) continue;
        a.marks = next;
        changed.insert(p->tab);
        emit paneMarksChanged(id);
    }
    for (TabId tab : changed) emit tabAppearanceChanged(tab);
}

st::sessions::TabColor WorkspaceController::paneColor(PaneId pane) const {
    const auto it = m_colors.find(pane);
    return it != m_colors.end() ? it->second : st::sessions::TabColor::None;
}

void WorkspaceController::refreshColors() {
    if (m_manager == nullptr || m_shuttingDown) return;
    for (const auto& [id, term] : m_terminals) {
        const Pane* p = m_ws.pane(id);
        if (p == nullptr || p->kind != PaneKind::Saved) continue;
        auto s = m_manager->getSession(p->savedSessionId);
        if (s.ok()) m_paneInfo[id].name = QString::fromStdString(s.value().name);  // a renamed session
        const auto color = s.ok() ? s.value().tabColor : st::sessions::TabColor::None;
        if (paneColor(id) == color) continue;
        m_colors[id] = color;
        emit tabAppearanceChanged(p->tab);
    }
}

// ----------------------------------------------------------- tabs / panes

void WorkspaceController::rememberClosedTab(TabId tab) {
    if (m_shuttingDown) {
        return;
    }
    if (auto snap = m_ws.snapshotTab(tab, true)) {
        m_closedTabs.push_front(std::move(*snap));
        while (m_closedTabs.size() > kMaxClosedTabs) {
            m_closedTabs.pop_back();
        }
    }
}

void WorkspaceController::closePane(PaneId pane) {
    const Pane* p = m_ws.pane(pane);
    if (p == nullptr || refuse(pane)) {
        return;
    }
    const TabId tab = p->tab;
    if (m_ws.paneOrder(tab).size() == 1) {
        closeTab(tab);
        return;
    }
    if (Scratchpad* pad = scratchpad(pane); pad != nullptr && !pad->confirmClose()) return;
    if (m_ws.pane(pane) == nullptr) return;  // something else closed it during the question
    const PaneId previousActive = m_ws.tab(tab)->activePane;
    const auto result = m_ws.closePane(pane);
    if (!result) {
        return;
    }
    destroyTerminal(pane);
    m_origins.erase(pane);
    ST_INFO("workspace", "pane {} closed in tab {}", pane, tab);
    emit layoutChanged(tab);
    if (previousActive == pane) {
        emit activePaneChanged(tab, result->newActive);
    }
    emit tabAppearanceChanged(tab);
    markDirty();
    pumpQueue();
}

void WorkspaceController::closeActivePane() { closePane(m_ws.activePane()); }

void WorkspaceController::closeTab(TabId tab) {
    if (m_ws.tab(tab) == nullptr) {
        return;
    }
    if (tabLocked(tab)) {
        emit errorOccurred(tr("The tab stays open: a session in it is locked."));
        return;
    }
    for (PaneId pane : m_ws.paneOrder(tab)) {
        if (Scratchpad* pad = scratchpad(pane); pad != nullptr && !pad->confirmClose()) return;
    }
    if (m_ws.tab(tab) == nullptr) return;  // something else closed it during the question
    rememberClosedTab(tab);
    const WindowId window = m_ws.tab(tab)->window;
    const auto removed = m_ws.closeTab(tab);
    for (PaneId id : removed) {  // begin stopping everything first, then release one by one
        if (ActiveTerminal* t = terminal(id)) {
            t->requestShutdown();
        }
    }
    for (PaneId id : removed) {
        destroyTerminal(id);
        m_origins.erase(id);
    }
    ST_INFO("workspace", "tab {} closed ({} panes)", tab, removed.size());
    emit tabRemoved(tab);
    emitActive(window);
    markDirty();
    pumpQueue();
}

void WorkspaceController::emitActive(WindowId window) {
    if (const TabId now = m_ws.activeTabId(window); now != kNoId) {
        markSeen(now);
        emit activeTabChanged(now);
        emit activePaneChanged(now, m_ws.activePane(window));
    }
}

void WorkspaceController::closeOtherTabs(TabId keep) {
    const Tab* kept = m_ws.tab(keep);
    if (kept == nullptr) return;
    for (TabId id : m_ws.windowTabs(kept->window)) {  // of the same window only
        if (id != keep) closeTab(id);
    }
}

void WorkspaceController::closeTabsToRight(TabId tab) {
    const auto idx = m_ws.tabIndex(tab);
    if (!idx) {
        return;
    }
    const auto ids = m_ws.windowTabs(m_ws.tab(tab)->window);
    for (std::size_t i = *idx + 1; i < ids.size(); ++i) {
        closeTab(ids[i]);
    }
}

void WorkspaceController::closeTabsToLeft(TabId tab) {
    const auto index = m_ws.tabIndex(tab);
    if (!index || *index == 0) return;
    const auto ids = m_ws.windowTabs(m_ws.tab(tab)->window);
    for (std::size_t i = 0; i < *index; ++i) closeTab(ids[i]);
}

void WorkspaceController::closeAllTabs(WindowId window) {
    const auto ids = m_ws.windowTabs(window != kNoId ? window : m_ws.activeWindowId());
    for (auto it = ids.rbegin(); it != ids.rend(); ++it) closeTab(*it);
}

void WorkspaceController::instantiate(const Workspace::Imported& imported, bool launchPanes) {
    for (PaneId id : imported.panes) {
        m_origins[id] = {};
        createTerminalFor(id);
    }
    emit tabAdded(imported.tab);
    for (PaneId id : imported.panes) {
        if (launchPanes) {
            launch(id);
        } else {
            m_restoreQueue.push_back(id);
        }
    }
}

bool WorkspaceController::reopenClosedTab() {
    if (m_closedTabs.empty() || m_shuttingDown) {
        return false;
    }
    syncViewed();
    TabSnapshot snap = std::move(m_closedTabs.front());
    m_closedTabs.pop_front();
    const auto imported = m_ws.importTab(snap);
    if (!imported) {
        return false;
    }
    ST_INFO("workspace", "closed tab reopened as tab {} ({} panes)", imported->tab, imported->panes.size());
    instantiate(*imported, true);
    emit activeTabChanged(imported->tab);
    emit activePaneChanged(imported->tab, m_ws.activePane());
    markDirty();
    return true;
}

void WorkspaceController::activateTab(TabId tab) {
    const Tab* t = m_ws.tab(tab);
    if (t == nullptr || m_ws.activeTabId() == tab) {
        return;
    }
    const WindowId before = m_ws.activeWindowId();
    syncViewed();
    m_ws.setActiveTab(tab);
    if (before != t->window) emit activeWindowChanged(t->window);
    emitActive(t->window);
    markDirty();
}

void WorkspaceController::activateNextTab(bool forward) {
    const auto tabs = m_ws.windowTabs(m_ws.activeWindowId());
    if (tabs.size() < 2) {
        return;
    }
    const std::size_t i = m_ws.tabIndex(m_ws.activeTabId()).value_or(0);
    const std::size_t n = tabs.size();
    activateTab(tabs[forward ? (i + 1) % n : (i + n - 1) % n]);
}

void WorkspaceController::activateTabAt(int index) {
    const auto tabs = m_ws.windowTabs(m_ws.activeWindowId());
    if (index >= 0 && index < static_cast<int>(tabs.size())) {
        activateTab(tabs[static_cast<std::size_t>(index)]);
    }
}

bool WorkspaceController::moveTab(TabId tab, int newIndex) {
    if (newIndex < 0 || !m_ws.moveTab(tab, static_cast<std::size_t>(newIndex))) {
        return false;
    }
    emit tabMoved(tab, static_cast<int>(m_ws.tabIndex(tab).value_or(0)));
    markDirty();
    return true;
}

void WorkspaceController::focusPane(PaneId pane) {
    const Pane* p = m_ws.pane(pane);
    if (p == nullptr) {
        return;
    }
    const TabId tab = p->tab;
    const WindowId window = m_ws.tab(tab)->window;
    const bool windowChanged = m_ws.activeWindowId() != window;
    const bool tabChanged = m_ws.activeTabId(window) != tab;
    const bool paneChanged = m_ws.tab(tab)->activePane != pane;
    if (!windowChanged && !tabChanged && !paneChanged) {
        return;
    }
    syncViewed();
    m_ws.focusPane(pane);
    if (windowChanged) emit activeWindowChanged(window);
    if (!tabChanged && !paneChanged) return;  // only the window is another one; its tab and pane were active before
    if (tabChanged) {
        markSeen(tab);
        emit activeTabChanged(tab);
    }
    emit activePaneChanged(tab, pane);
    emit tabAppearanceChanged(tab);
    markDirty();
}

void WorkspaceController::focusNextPane(bool forward) {
    if (const auto next = m_ws.focusNext(m_ws.activeTabId(), forward)) {
        emit activePaneChanged(m_ws.activeTabId(), *next);
        emit tabAppearanceChanged(m_ws.activeTabId());
        markDirty();
    }
}

void WorkspaceController::renameTab(TabId tab, const QString& title) {
    if (tabLocked(tab)) {
        emit message(tr("This session is locked."));
        return;
    }
    std::optional<std::string> t;
    if (!title.trimmed().isEmpty()) {
        t = toStd(title.trimmed().left(256));
    }
    if (m_ws.renameTab(tab, std::move(t))) {
        emit tabAppearanceChanged(tab);
        markDirty();
    }
}

void WorkspaceController::setSplitRatio(TabId tab, SplitId split, double ratio) {
    if (m_ws.setSplitRatio(tab, split, ratio)) {
        markDirty();
    }
}

// ---------------------------------------------------- persistence / restore

WorkspaceSnapshot WorkspaceController::snapshotWorkspace() const {
    WorkspaceSnapshot all = m_ws.snapshot(true);
    if (m_windowState) {
        for (std::size_t i = 0; i < all.windows.size(); ++i) m_windowState(m_ws.windows()[i].id, all.windows[i]);
    }
    // Windows without a tab that can be brought back are not kept.
    WorkspaceSnapshot out;
    for (std::size_t i = 0; i < all.windows.size(); ++i) {
        if (static_cast<int>(i) == all.activeWindow) out.activeWindow = static_cast<int>(out.windows.size());
        if (!all.windows[i].tabs.empty()) out.windows.push_back(std::move(all.windows[i]));
    }
    out.activeWindow = std::clamp(out.activeWindow, 0, std::max(0, static_cast<int>(out.windows.size()) - 1));
    return out;
}

bool WorkspaceController::saveWorkspace() {
    if (m_manager == nullptr) {
        return false;
    }
    const auto saved = m_manager->saveWorkspaceState(toJson(snapshotWorkspace()));
    if (!saved.ok()) {
        ST_WARN("workspace", "workspace layout not saved: {}", saved.error().message);
    }
    return saved.ok();
}

namespace {

struct Decisions {
    std::unordered_map<std::string, MissingDecision> byId;
    int removed = 0;
};

std::unique_ptr<NodeSnapshot> applyDecisions(std::unique_ptr<NodeSnapshot> n, const std::unordered_set<std::string>& known,
                                             const WorkspaceController::MissingHandler& handler, Decisions& d, int& missing) {
    if (n->leaf) {
        if (n->pane.kind != PaneKind::Saved || known.count(n->pane.savedSessionId) != 0) {
            return n;
        }
        ++missing;
        auto it = d.byId.find(n->pane.savedSessionId);
        if (it == d.byId.end()) {
            MissingDecision decision;
            if (handler) {
                decision = handler({QString::fromStdString(n->pane.savedSessionId), QString::fromStdString(n->pane.title)});
            }
            it = d.byId.emplace(n->pane.savedSessionId, decision).first;
        }
        switch (it->second.action) {
            case MissingAction::Remove: ++d.removed; return nullptr;
            case MissingAction::Rebind:
                if (!it->second.newSessionId.isEmpty()) {
                    n->pane.savedSessionId = it->second.newSessionId.toStdString();
                }
                return n;
            case MissingAction::Keep: return n;
        }
        return n;
    }
    auto a = applyDecisions(std::move(n->first), known, handler, d, missing);
    auto b = applyDecisions(std::move(n->second), known, handler, d, missing);
    if (a && b) {
        n->first = std::move(a);
        n->second = std::move(b);
        return n;
    }
    return a ? std::move(a) : std::move(b);
}

}  // namespace

RestoreReport WorkspaceController::restoreWorkspace(const MissingHandler& handler) {
    RestoreReport report;
    report.attempted = true;
    const auto skip = [&](const QString& why) {
        report.skipped = true;
        report.reason = why;
        ST_INFO("workspace", "workspace restore skipped: {}", why.toStdString());
        return report;
    };
    if (m_manager == nullptr) {
        return skip(tr("no session database"));
    }
    const auto stored = m_manager->loadWorkspaceState();
    if (!stored.ok()) {
        return skip(QString::fromStdString(stored.error().message));
    }
    if (!stored.value()) {
        return skip(tr("no saved workspace"));
    }
    std::string error;
    auto snapshot = workspaceFromJson(*stored.value(), &error);
    if (!snapshot) {
        ST_WARN("workspace", "stored workspace is unusable ({}); starting empty and leaving it untouched until exit", error);
        return skip(tr("the saved workspace is unusable: %1").arg(QString::fromStdString(error)));
    }
    if (snapshot->tabCount() == 0) {
        return skip(tr("the saved workspace was empty"));
    }
    return openSnapshot(std::move(*snapshot), handler);
}

RestoreReport WorkspaceController::openSnapshot(WorkspaceSnapshot snapshot, const MissingHandler& handler) {
    RestoreReport report;
    report.attempted = true;
    if (windowLockScope(m_ws.activeWindowId()) != LockScope::None) {
        report.skipped = true;
        report.reason = tr("The window is locked.");
        return report;
    }
    std::unordered_set<std::string> known;
    bool haveList = false;
    if (auto list = m_manager->listSessions(); list.ok()) {
        haveList = true;
        for (const auto& s : list.value()) {
            known.insert(s.id);
        }
    }

    Decisions decisions;
    std::optional<WindowId> activeWindow;
    for (std::size_t w = 0; w < snapshot.windows.size(); ++w) {
        WindowSnapshot& windowSnap = snapshot.windows[w];
        if (haveList) {
            for (TabSnapshot& tabSnap : windowSnap.tabs) {
                tabSnap.root = applyDecisions(std::move(tabSnap.root), known, handler, decisions, report.missingSessions);
            }
        }
        if (std::none_of(windowSnap.tabs.begin(), windowSnap.tabs.end(), [](const TabSnapshot& t) { return t.root != nullptr; })) continue;
        // The active window takes the first group when it is empty; every other group gets a window of its own.
        const WindowId current = m_ws.activeWindowId();
        const bool reuse = report.windows == 0 && m_ws.windowTabs(current).empty();
        const auto window = reuse ? std::optional(current) : openWindow();
        if (!window) {
            emit errorOccurred(tr("No more windows can be opened."));
            break;
        }
        emit windowStateRestored(*window, windowSnap);
        std::vector<TabId> restored;
        int activeRestored = -1;
        for (std::size_t i = 0; i < windowSnap.tabs.size(); ++i) {
            if (!windowSnap.tabs[i].root) continue;
            const auto imported = m_ws.importTab(windowSnap.tabs[i], std::nullopt, *window);
            if (!imported) continue;
            instantiate(*imported, false);
            restored.push_back(imported->tab);
            report.panes += static_cast<int>(imported->panes.size());
            if (static_cast<int>(i) == windowSnap.activeTab) activeRestored = static_cast<int>(restored.size()) - 1;
        }
        if (restored.empty()) {
            if (!reuse) closeWindow(*window);
            continue;
        }
        ++report.windows;
        report.tabs += static_cast<int>(restored.size());
        m_ws.setActiveTab(restored[static_cast<std::size_t>(std::max(0, activeRestored))]);
        emitActive(*window);
        if (static_cast<int>(w) == snapshot.activeWindow) activeWindow = window;
    }
    report.removedPanes = decisions.removed;
    if (report.tabs == 0) {
        report.skipped = true;
        report.reason = tr("no tab could be restored");
        ST_INFO("workspace", "workspace restore skipped: no tab could be restored");
        return report;
    }
    if (activeWindow) setActiveWindow(*activeWindow);
    ST_INFO("workspace", "workspace restored: {} windows, {} tabs, {} panes ({} missing sessions)", report.windows, report.tabs, report.panes,
            report.missingSessions);
    if (!m_restoreQueue.empty()) {
        m_restoreTimer.start(0);
    }
    return report;
}

void WorkspaceController::recordRecent(PaneId pane) {
    const auto it = m_origins.find(pane);
    if (!m_rememberRecent || m_manager == nullptr || it == m_origins.end()) return;
    st::sessions::RecentTarget target;  // where, not how: no key path, no options, and there is no secret to leave out
    if (const auto& o = it->second; o.ssh) {
        target = {st::sessions::Protocol::Ssh, o.ssh->host, o.ssh->port, o.ssh->username, 0};
    } else if (o.telnet) {
        target = {st::sessions::Protocol::Telnet, o.telnet->endpoint.host, o.telnet->endpoint.port, {}, 0};
    } else if (o.raw) {
        target = {st::sessions::Protocol::RawTcp, o.raw->endpoint.host, o.raw->endpoint.port, {}, 0};
    } else {
        return;
    }
    if (const auto saved = m_manager->recordRecentTarget(target); !saved.ok()) ST_WARN("workspace", "recent target not stored: {}", saved.error().message);
}

// ------------------------------------------------------------ auto sessions

std::optional<PaneId> WorkspaceController::openSavedLater(const st::sessions::SavedSession& session) {
    Pane seed;
    seed.kind = PaneKind::Saved;
    seed.savedSessionId = session.id;
    seed.title = session.name;
    const auto id = place(std::move(seed), Placement::NewTab, {});
    if (id) {
        m_restoreQueue.push_back(*id);
        if (!m_restoreTimer.isActive()) m_restoreTimer.start(0);
    }
    return id;
}

AutoStartReport WorkspaceController::openAutoSessions(const MissingHandler& handler) {
    using Kind = st::sessions::AutoStartItem::Kind;
    AutoStartReport report;
    if (m_manager == nullptr || m_shuttingDown) return report;
    const auto items = m_manager->autoStart();
    const auto sessions = m_manager->listSessions();
    const auto folders = m_manager->listFolders();
    if (!items.ok() || !sessions.ok() || !folders.ok() || items.value().empty()) return report;

    std::unordered_set<std::string> open;
    for (const auto& tab : m_ws.tabs()) {
        for (PaneId p : m_ws.paneOrder(tab->id)) {
            if (const Pane* pane = m_ws.pane(p); pane != nullptr && pane->kind == PaneKind::Saved) open.insert(pane->savedSessionId);
        }
    }
    const TabId front = m_ws.activeTabId();
    const WindowId window = m_ws.activeWindowId();
    TabId first = kNoId;
    const auto start = [&](const st::sessions::SavedSession& s) {
        if (!s.enabled) return;
        if (!open.insert(s.id).second) {
            ++report.alreadyOpen;
            return;
        }
        const auto pane = openSavedLater(s);
        if (!pane) return;
        ++report.sessions;
        if (first == kNoId) first = m_ws.pane(*pane)->tab;
    };
    // A folder stands for everything below it when the application starts.
    const std::function<void(const std::string&, int)> startFolder = [&](const std::string& folder, int depth) {
        for (const auto& s : sessions.value()) {
            if (s.folderId && *s.folderId == folder) start(s);
        }
        for (const auto& f : folders.value()) {
            if (f.parentId && *f.parentId == folder && depth < 64) startFolder(f.id, depth + 1);
        }
    };
    std::optional<std::string> snapshotId;
    for (const auto& item : items.value()) {
        if (item.kind == Kind::Folder) {
            startFolder(item.id, 0);
        } else if (item.kind == Kind::Session) {
            for (const auto& s : sessions.value()) {
                if (s.id == item.id) start(s);
            }
        } else {
            snapshotId = item.id;
        }
    }
    // The tab that was in front stays in front; otherwise the first auto session.
    if (const TabId back = front != kNoId ? front : first; back != kNoId) activateTab(back);
    if (snapshotId) {
        if (auto stored = m_manager->getSnapshot(*snapshotId); stored.ok()) {
            std::string why;
            if (auto snapshot = workspaceFromJson(stored.value().json, &why)) {
                report.snapshot = !openSnapshot(std::move(*snapshot), handler).skipped;
            } else {
                emit errorOccurred(tr("The snapshot \"%1\" cannot be opened: %2").arg(QString::fromStdString(stored.value().name), QString::fromStdString(why)));
            }
        }
        if (front != kNoId || first != kNoId) setActiveWindow(window);
    }
    ST_INFO("workspace", "auto sessions: {} opened, {} already open, snapshot {}", report.sessions, report.alreadyOpen, report.snapshot ? "opened" : "none");
    return report;
}

// ---------------------------------------------------------------- shutdown

void WorkspaceController::shutdown() {
    if (m_shuttingDown) {
        return;
    }
    saveWorkspace();
    m_shuttingDown = true;
    m_saveTimer.stop();
    m_restoreTimer.stop();
    m_marksTimer.stop();
    m_slotTimer.stop();
    m_queue.clear();
    m_restoreQueue.clear();
    m_reconnect.clear();
    m_heldPanes.clear();
    m_logon.clear();
    m_macros.clear();
    m_recorder.reset();
    m_recordingPane.reset();
    for (auto& [id, t] : m_terminals) {
        t->requestShutdown();
    }
    ST_INFO("workspace", "shutdown requested for {} terminals", m_terminals.size());
}

void WorkspaceController::destroyAllTerminals() {
    m_shuttingDown = true;
    m_saveTimer.stop();
    m_restoreTimer.stop();
    for (auto& [id, t] : m_terminals) {
        t->blockSignals(true);  // no status/title callbacks into a half-destroyed workspace
        t->requestShutdown();
    }
    m_terminals.clear();
    m_activity.clear();
    m_colors.clear();
    m_origins.clear();
    m_queue.clear();
    m_restoreQueue.clear();
    m_ws = Workspace{};
}

}  // namespace st::ui
