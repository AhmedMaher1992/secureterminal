#include "ui/WorkspaceController.h"

#include <QMessageBox>
#include <QPushButton>

#include "conn/RawTcpTransport.h"
#include "conn/SerialTransport.h"
#include "conn/TelnetTransport.h"

#include <QDir>
#include <QPointer>
#include <algorithm>
#include <unordered_map>
#include <unordered_set>

#include "app/AppPaths.h"
#include "common/Logger.h"
#include "security/HostKeyStore.h"
#include "sessions/SessionLauncher.h"
#include "sessions/SessionManager.h"
#include "terminal/SecretPrompt.h"
#include "terminal/TerminalSession.h"
#include "ui/ActiveTerminal.h"
#include "ui/LogonRunner.h"
#include "ui/MacroRecorder.h"
#include "ui/MacroRunner.h"
#include "ui/ReconnectScheduler.h"
#include "terminal/TerminalTransport.h"
#include "workspace/WorkspaceState.h"

namespace st::ui {

using namespace st::workspace;
using st::sessions::TerminalProfile;

namespace {
constexpr std::size_t kMaxClosedTabs = 10;
constexpr int kSaveDelayMs = 1500;

std::string toStd(const QString& s) { return s.toStdString(); }

bool isSensitivePrompt(const st::terminal::TerminalSession& session) {
    const auto& terminal = session.terminal();
    const auto& cursor = terminal.cursor();
    const std::int64_t lineId = terminal.screenTopLine() + cursor.row;
    bool wrapped = false;
    std::vector<st::term::Cell> scratch;
    const auto cells = terminal.line(lineId, scratch, wrapped);
    std::string text;
    for (const auto& cell : cells) {
        if (!cell.isContinuation()) st::term::appendCellText(text, cell, terminal.clusters());
    }
    return st::terminal::looksLikeSecretPrompt(text);
}

/// Whether input about to go to this pane is part of a secret answer. Once a prompt was seen, the pane stays secret
/// until Enter, Ctrl+C or Ctrl+D reached it (SecretInput::sent), whatever the server echoes meanwhile.
bool secretInputNow(ActiveTerminal& t) { return t.secretInput().check(isSensitivePrompt(*t.session())); }
}  // namespace

WorkspaceController::WorkspaceController(QObject* parent) : QObject(parent) {
    m_saveTimer.setSingleShot(true);
    m_saveTimer.setInterval(kSaveDelayMs);
    connect(&m_saveTimer, &QTimer::timeout, this, [this] { saveWorkspace(); });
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

WorkspaceController::~WorkspaceController() { destroyAllTerminals(); }

void WorkspaceController::setDataDirectory(const QString& dir) {
    m_dataDir = dir;
    m_hostKeys.reset();
}

std::shared_ptr<st::security::HostKeyStore> WorkspaceController::hostKeys() {
    if (!m_hostKeys) {
        const QString dir = m_dataDir.isEmpty() ? st::app::AppPaths::resolve().dataDir : m_dataDir;
        m_hostKeys = std::make_shared<st::security::KnownHostsFile>(QDir(dir).filePath(QStringLiteral("known_hosts")).toStdString());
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

QString WorkspaceController::tabTitle(TabId tab) const { return QString::fromStdString(m_ws.displayTitle(tab)); }

int WorkspaceController::connectingCount() const {
    int n = 0;
    for (const auto& [id, t] : m_terminals) {
        n += isConnecting(t->status()) ? 1 : 0;
    }
    return n;
}

void WorkspaceController::markDirty() {
    if (m_manager != nullptr && !m_shuttingDown) {
        m_saveTimer.start();
    }
}

// ------------------------------------------------------------- terminals

void WorkspaceController::createTerminalFor(PaneId pane) {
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
    connect(term.get(), &ActiveTerminal::connectionEnded, this,
            [this, pane](const st::ssh::ConnectionEnd& end, const QString& reason) { onConnectionEnded(pane, end, reason); });
    term->transfer()->setDialogs(m_transferDialogs);
    term->transfer()->setAutoDetect(m_transferAutoDetect);
    connect(term->transfer(), &TerminalTransfer::progressChanged, this,
            [this, pane](const st::sftp::TransferProgress& p) { emit transferProgress(pane, p); });
    connect(term->transfer(), &TerminalTransfer::activeChanged, this, [this, pane](bool active) {
        if (active) cancelMacro(pane, tr("stopped: a file transfer started in this pane."));  // never runs alongside a transfer
        emit transferActiveChanged(pane, active);
    });
    connect(term.get(), &ActiveTerminal::cleanExit, this, [this, pane] {
        QTimer::singleShot(0, this, [this, pane] {
            if (m_ws.pane(pane) != nullptr) {
                closePane(pane);
            }
        });
    });
    m_terminals[pane] = std::move(term);
}

void WorkspaceController::setTransferDialogs(TerminalTransferDialogs dialogs) {
    m_transferDialogs = std::move(dialogs);
    for (auto& [pane, term] : m_terminals) term->transfer()->setDialogs(m_transferDialogs);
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
    m_broadcastPanes.erase(pane);
    if (m_broadcastPanes.empty() && m_broadcastMode == BroadcastMode::SelectedPanes) setBroadcastMode(BroadcastMode::Disabled);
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
    if (status == PaneStatus::Disconnected || status == PaneStatus::Failed) {
        ST_INFO("workspace", "session {} on pane {} ended", p->savedSessionId.empty() ? std::string("(unsaved)") : p->savedSessionId, pane);
    }
    if (status == PaneStatus::Running) {
        if (const auto it = m_reconnect.find(pane); it != m_reconnect.end()) {
            it->second->connected();
        }
        startLogonActions(pane);  // once per login (a reconnect is a new login)
    } else if (status == PaneStatus::Failed || status == PaneStatus::Disconnected) {
        if (const auto it = m_logon.find(pane); it != m_logon.end() && it->second->state() == LogonRunner::State::Running) {
            it->second->cancel();
        }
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
    if (m_ws.tabs().empty() || m_ws.activePane() == kNoId) {
        placement = Placement::NewTab;
    }
    PaneId id = kNoId;
    TabId tab = kNoId;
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
    if (p == nullptr || p->kind != PaneKind::LocalShell || terminal(pane) == nullptr || m_shuttingDown) return false;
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
                    t->startSsh(*plan.ssh, hostKeys(), std::move(plan.password), std::move(plan.passphrase), m_dialogParent, std::move(hopSecrets));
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
                t->startSsh(adHoc, hostKeys(), {}, {}, m_dialogParent);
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
        raw->setSecretGate([this, name, connection] { return confirmCleartextSecret(name, connection); });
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

bool WorkspaceController::confirmCleartextSecret(const QString& name, const QString& connection) {
    if (m_confirmCleartextSecret) return m_confirmCleartextSecret(name, connection);
    QMessageBox box(QMessageBox::Warning, tr("Send the saved password unencrypted?"),
                    tr("\"%1\" is about to send its saved password over %2.\n\n"
                       "This connection is not encrypted: anyone on the network path can read the password.")
                        .arg(name, connection),
                    QMessageBox::NoButton, m_dialogParent);
    auto* send = box.addButton(tr("Send it"), QMessageBox::AcceptRole);
    auto* keep = box.addButton(tr("Don't send"), QMessageBox::RejectRole);
    box.setDefaultButton(keep);
    box.exec();
    return box.clickedButton() == send;
}

// ------------------------------------------------------------------------------------------------------ macros

MacroRunner* WorkspaceController::macroRunner(PaneId pane) const {
    const auto it = m_macros.find(pane);
    return it == m_macros.end() ? nullptr : it->second.get();
}

void WorkspaceController::cancelMacro(PaneId pane, const QString& why) {
    if (MacroRunner* r = macroRunner(pane); r != nullptr && r->running()) r->cancel(why);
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
            if (p == nullptr || t == nullptr || !isLive(p->status)) continue;
            QString title = tabTitle(tab->id);
            if (panes.size() > 1) title += tr(" (pane %1: %2)").arg(n).arg(t->title());
            out.emplace_back(id, title);
        }
    }
    return out;
}

int WorkspaceController::runMacro(const st::sessions::Macro& macro, const std::vector<PaneId>& targets, QStringList* refused) {
    int started = 0;
    for (PaneId pane : targets) {
        const Pane* p = m_ws.pane(pane);
        ActiveTerminal* t = terminal(pane);
        auto refuse = [&](const QString& why) {
            if (refused != nullptr) refused->push_back(why);
        };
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
        sink.send = [session](const QByteArray& bytes) {
            if (session) session->sendBytes(bytes);
        };
        sink.key = [session](const st::term::KeyEvent& e) {
            if (session) session->sendKey(e);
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
                sink.secretGate = [this, name, connection] { return confirmCleartextSecret(name, connection); };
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
    QByteArray bytes = text.toUtf8();
    if (appendEnter) bytes.append('\r');
    int sent = 0;
    for (PaneId pane : targets) {
        const Pane* p = m_ws.pane(pane);
        ActiveTerminal* t = terminal(pane);
        if (p == nullptr || t == nullptr || !isLive(p->status)) {
            if (refused != nullptr) refused->push_back(tr("%1: not connected").arg(p != nullptr ? tabTitle(p->tab) : tr("pane")));
            continue;
        }
        if (t->session()->inputBlocked()) {
            if (refused != nullptr) refused->push_back(tr("%1: a file transfer is running").arg(tabTitle(p->tab)));
            continue;
        }
        t->session()->sendBytes(bytes);
        ++sent;
    }
    return sent;
}

bool WorkspaceController::startRecording(PaneId pane) {
    const Pane* p = m_ws.pane(pane);
    if (m_recorder || p == nullptr || terminal(pane) == nullptr || !isLive(p->status)) return false;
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
    if (p == nullptr || terminal(pane) == nullptr || m_shuttingDown) {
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

void WorkspaceController::routeKeyboardInput(PaneId source, const QByteArray& bytes) {
    if (bytes.isEmpty()) return;
    ActiveTerminal* sourceTerminal = terminal(source);
    const Pane* sourcePane = m_ws.pane(source);
    if (sourceTerminal == nullptr || sourcePane == nullptr || !isLive(sourcePane->status)) return;
    const bool sourceSecret = secretInputNow(*sourceTerminal);
    if (m_recorder && m_recordingPane == source && !sourceTerminal->session()->inputBlocked()) {
        // Checked per input: what is typed while a password or code prompt is being answered never reaches the
        // recorder's steps.
        m_recorder->typed(bytes, sourceSecret);
    }
    std::vector<PaneId> targets;
    switch (m_broadcastMode) {
        case BroadcastMode::Disabled: targets.push_back(source); break;
        case BroadcastMode::ActivePane: targets.push_back(m_ws.activePane()); break;
        case BroadcastMode::SelectedPanes:
            targets.assign(m_broadcastPanes.begin(), m_broadcastPanes.end());
            targets.push_back(source);
            break;
        case BroadcastMode::EntireWorkspace:
            for (const auto& tab : m_ws.tabs()) {
                const auto panes = m_ws.paneOrder(tab->id);
                targets.insert(targets.end(), panes.begin(), panes.end());
            }
            break;
    }
    std::unordered_set<PaneId> unique;
    targets.erase(std::remove_if(targets.begin(), targets.end(), [&unique](PaneId id) { return !unique.insert(id).second; }), targets.end());
    if (m_broadcastMode != BroadcastMode::Disabled) {
        for (PaneId id : targets) {
            ActiveTerminal* target = terminal(id);
            const Pane* pane = m_ws.pane(id);
            if (target != nullptr && pane != nullptr && isLive(pane->status) && (sourceSecret || secretInputNow(*target))) {
                emit broadcastInputSuppressed(tr("Broadcast suspended: a pane appears to be asking for a password or verification code."));
                sourceTerminal->session()->sendBytes(bytes);
                sourceTerminal->secretInput().sent(std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())));
                return;
            }
        }
    }
    for (PaneId id : targets) {
        ActiveTerminal* target = terminal(id);
        const Pane* pane = m_ws.pane(id);
        if (target != nullptr && pane != nullptr && isLive(pane->status) && !target->session()->inputBlocked()) {
            target->session()->sendBytes(bytes);
            target->secretInput().sent(std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())));
        }
    }
}

void WorkspaceController::routePasteInput(PaneId source, const QString& text) {
    if (text.isEmpty()) return;
    ActiveTerminal* sourceTerminal = terminal(source);
    const Pane* sourcePane = m_ws.pane(source);
    if (sourceTerminal == nullptr || sourcePane == nullptr || !isLive(sourcePane->status)) return;
    const bool sourceSecret = secretInputNow(*sourceTerminal);
    const QByteArray utf8 = text.toUtf8();
    if (m_recorder && m_recordingPane == source && !sourceTerminal->session()->inputBlocked()) {
        m_recorder->pasted(text, sourceSecret);
    }
    std::vector<PaneId> targets;
    switch (m_broadcastMode) {
        case BroadcastMode::Disabled: targets.push_back(source); break;
        case BroadcastMode::ActivePane: targets.push_back(m_ws.activePane()); break;
        case BroadcastMode::SelectedPanes:
            targets.assign(m_broadcastPanes.begin(), m_broadcastPanes.end());
            targets.push_back(source);
            break;
        case BroadcastMode::EntireWorkspace:
            for (const auto& tab : m_ws.tabs()) {
                const auto panes = m_ws.paneOrder(tab->id);
                targets.insert(targets.end(), panes.begin(), panes.end());
            }
            break;
    }
    std::unordered_set<PaneId> unique;
    targets.erase(std::remove_if(targets.begin(), targets.end(), [&unique](PaneId id) { return !unique.insert(id).second; }), targets.end());
    if (m_broadcastMode != BroadcastMode::Disabled) {
        for (PaneId id : targets) {
            ActiveTerminal* target = terminal(id);
            const Pane* pane = m_ws.pane(id);
            if (target != nullptr && pane != nullptr && isLive(pane->status) && (sourceSecret || secretInputNow(*target))) {
                emit broadcastInputSuppressed(tr("Broadcast suspended: a pane appears to be asking for a password or verification code."));
                sourceTerminal->session()->paste(text);
                sourceTerminal->secretInput().sent(utf8.toStdString());
                return;
            }
        }
    }
    for (PaneId id : targets) {
        ActiveTerminal* target = terminal(id);
        const Pane* pane = m_ws.pane(id);
        if (target != nullptr && pane != nullptr && isLive(pane->status) && !target->session()->inputBlocked()) {
            target->session()->paste(text);
            target->secretInput().sent(utf8.toStdString());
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
    if (p == nullptr) {
        return;
    }
    const TabId tab = p->tab;
    if (m_ws.paneOrder(tab).size() == 1) {
        closeTab(tab);
        return;
    }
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
    rememberClosedTab(tab);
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
    if (const TabId now = m_ws.activeTabId(); now != kNoId) {
        emit activeTabChanged(now);
        emit activePaneChanged(now, m_ws.activePane());
    }
    markDirty();
    pumpQueue();
}

void WorkspaceController::closeOtherTabs(TabId keep) {
    std::vector<TabId> ids;
    for (const auto& t : m_ws.tabs()) {
        if (t->id != keep) {
            ids.push_back(t->id);
        }
    }
    for (TabId id : ids) {
        closeTab(id);
    }
}

void WorkspaceController::closeTabsToRight(TabId tab) {
    const auto idx = m_ws.tabIndex(tab);
    if (!idx) {
        return;
    }
    std::vector<TabId> ids;
    for (std::size_t i = *idx + 1; i < m_ws.tabs().size(); ++i) {
        ids.push_back(m_ws.tabs()[i]->id);
    }
    for (TabId id : ids) {
        closeTab(id);
    }
}

void WorkspaceController::closeTabsToLeft(TabId tab) {
    const auto index = m_ws.tabIndex(tab);
    if (!index || *index == 0) return;
    std::vector<TabId> ids;
    ids.reserve(*index);
    for (std::size_t i = 0; i < *index; ++i) ids.push_back(m_ws.tabs()[i]->id);
    for (TabId id : ids) closeTab(id);
}

void WorkspaceController::closeAllTabs() {
    while (!m_ws.tabs().empty()) closeTab(m_ws.tabs().back()->id);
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
    if (m_ws.tab(tab) == nullptr || m_ws.activeTabId() == tab) {
        return;
    }
    m_ws.setActiveTab(tab);
    emit activeTabChanged(tab);
    emit activePaneChanged(tab, m_ws.activePane());
    markDirty();
}

void WorkspaceController::activateNextTab(bool forward) {
    const auto& tabs = m_ws.tabs();
    if (tabs.size() < 2) {
        return;
    }
    const std::size_t i = m_ws.tabIndex(m_ws.activeTabId()).value_or(0);
    const std::size_t n = tabs.size();
    activateTab(tabs[forward ? (i + 1) % n : (i + n - 1) % n]->id);
}

void WorkspaceController::activateTabAt(int index) {
    if (index >= 0 && index < static_cast<int>(m_ws.tabs().size())) {
        activateTab(m_ws.tabs()[static_cast<std::size_t>(index)]->id);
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
    const bool tabChanged = m_ws.activeTabId() != tab;
    const bool paneChanged = m_ws.tab(tab)->activePane != pane;
    if (!tabChanged && !paneChanged) {
        return;
    }
    m_ws.focusPane(pane);
    if (tabChanged) {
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

bool WorkspaceController::saveWorkspace() {
    if (m_manager == nullptr) {
        return false;
    }
    const auto saved = m_manager->saveWorkspaceState(toJson(m_ws.snapshot(true)));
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
    if (snapshot->tabs.empty()) {
        return skip(tr("the saved workspace was empty"));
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
    std::vector<TabId> restored;
    int activeRestored = -1;
    for (std::size_t i = 0; i < snapshot->tabs.size(); ++i) {
        TabSnapshot& tabSnap = snapshot->tabs[i];
        if (haveList) {
            tabSnap.root = applyDecisions(std::move(tabSnap.root), known, handler, decisions, report.missingSessions);
        }
        if (!tabSnap.root) {
            continue;
        }
        const auto imported = m_ws.importTab(tabSnap);
        if (!imported) {
            continue;
        }
        instantiate(*imported, false);
        restored.push_back(imported->tab);
        report.panes += static_cast<int>(imported->panes.size());
        if (static_cast<int>(i) == snapshot->activeTab) {
            activeRestored = static_cast<int>(restored.size()) - 1;
        }
    }
    report.removedPanes = decisions.removed;
    report.tabs = static_cast<int>(restored.size());
    if (restored.empty()) {
        return skip(tr("no tab could be restored"));
    }
    const TabId active = restored[static_cast<std::size_t>(std::max(0, activeRestored))];
    m_ws.setActiveTab(active);
    emit activeTabChanged(active);
    emit activePaneChanged(active, m_ws.activePane());
    ST_INFO("workspace", "workspace restored: {} tabs, {} panes ({} missing sessions)", report.tabs, report.panes,
            report.missingSessions);
    if (!m_restoreQueue.empty()) {
        m_restoreTimer.start(0);
    }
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
    m_queue.clear();
    m_restoreQueue.clear();
    m_reconnect.clear();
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
    m_origins.clear();
    m_queue.clear();
    m_restoreQueue.clear();
    m_ws = Workspace{};
}

}  // namespace st::ui
