#include "Catalog.h"

#include <libssh/libssh.h>

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QDialog>
#include <QDir>
#include <QDockWidget>
#include <QFile>
#include <QLabel>
#include <QCheckBox>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPushButton>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QTreeView>
#include <QtTest>
#include <set>

#include "app/Settings.h"
#include "conn_fixture.h"
#include "security/InMemoryCredentialStore.h"
#include "sessions/Portability.h"
#include "sessions/SessionManager.h"
#include "ssh/SshConfig.h"
#include "ssh_fixture.h"
#include "ui/AboutDialog.h"
#include "ui/ActiveSessionsPanel.h"
#include "ui/LockService.h"
#include "ui/Scratchpad.h"
#include "ui/ScratchpadRecovery.h"
#include "ui/BulkEditDialog.h"
#include "ui/CredentialSetsDialog.h"
#include "ui/DelimitedImportDialog.h"
#include "ui/ButtonBar.h"
#include "ui/CommandPanel.h"
#include "ui/CommandWindow.h"
#include "ui/TextFileDialogs.h"
#include "ui/ConnectBar.h"
#include "ui/ForwardingController.h"
#include "ui/ForwardingView.h"
#include "ui/MacroDialogs.h"
#include "ui/MainWindow.h"
#include "ui/OpenSshImportDialog.h"
#ifdef ST_HAVE_SSH
#include "ui/KeyGenDialog.h"
#include "ui/RemoteEditor.h"
#include "ui/UnsavedEdits.h"
#endif
#include "ui/SessionBrowser.h"
#include "ui/SessionImportDialog.h"
#include "ui/SftpBrowser.h"
#include "ui/SftpController.h"
#include "ui/SshDialogs.h"
#include "ui/TerminalTransfer.h"
#include "ui/ActiveTerminal.h"
#include "terminal/TerminalSession.h"
#include "terminal/TerminalTransport.h"
#include "ui/WindowManager.h"
#include "ui/WorkspaceController.h"
#include "ui/WorkspaceView.h"
#include "ui/terminal/TerminalView.h"
#include "workspace/WorkspaceState.h"

namespace gallery {

using namespace st::sessions;
using st::ui::MainWindow;

void settle(int ms) { QTest::qWait(ms); }

namespace {

QString clean(QString text) {
    const qsizetype tab = text.indexOf(QLatin1Char('\t'));
    if (tab >= 0) text.truncate(tab);
    text.remove(QLatin1Char('&'));
    return text.trimmed();
}

QAction* findIn(QMenu* menu, const QStringList& path, int depth) {
    for (QAction* a : menu->actions()) {
        if (a->isSeparator() || clean(a->text()) != path[depth]) continue;
        if (depth + 1 == path.size()) return a;
        if (a->menu() != nullptr) {
            if (QAction* found = findIn(a->menu(), path, depth + 1)) return found;
        }
    }
    return nullptr;
}

template <class Pred>
bool waitFor(Pred pred, int ms) {
    QElapsedTimer t;
    t.start();
    while (!pred()) {
        if (t.elapsed() > ms) return false;
        QTest::qWait(20);
    }
    return true;
}

// A fixed terminal screen: a short colourful log and a prompt (the same on every machine).
QByteArray logScreen() {
    QByteArray s;
    s += "\x1b[1;34mbuild-01\x1b[0m: nightly build #4127 started 2026-12-10 02:00:04\r\n";
    const char* steps[] = {"configure", "compile core", "compile ui", "unit tests", "package", "upload"};
    int i = 0;
    for (const char* step : steps) {
        s += QByteArray("  [\x1b[32m  OK  \x1b[0m] ") + step + "  (" + QByteArray::number(12 + i * 37) + " s)\r\n";
        ++i;
    }
    s += "  [\x1b[33mWARN\x1b[0m] 3 deprecation warnings in src/legacy/report.cpp\r\n";
    s += "  [\x1b[31mFAIL\x1b[0m] integration: timeout after 300 s (retry 1 of 2)\r\n";
    s += "  [\x1b[32m  OK  \x1b[0m] integration (retry)  (281 s)\r\n";
    s += "\x1b[1mSummary:\x1b[0m 412 tests, 0 failures, artefacts in /srv/builds/4127/\r\n\r\n";
    s += "\x1b[32mdeploy@build-01\x1b[0m:\x1b[34m/srv/builds\x1b[0m$ ls --color\r\n";
    s += "\x1b[34m4125\x1b[0m  \x1b[34m4126\x1b[0m  \x1b[34m4127\x1b[0m  latest.txt  \x1b[32mpromote.sh\x1b[0m  README\r\n";
    s += "\x1b[32mdeploy@build-01\x1b[0m:\x1b[34m/srv/builds\x1b[0m$ ";
    return s;
}

// The first screen of an SSH login (Phase 14): invented host, user and files.
QByteArray sshScreen() {
    const QByteArray prompt = "\x1b[1;32mdeploy@app-server\x1b[0m:\x1b[1;34m/srv/app\x1b[0m$ ";
    QByteArray s = "Welcome to app-server.\r\n\r\n";
    s += prompt + "ls --color\r\n";
    s += "\x1b[1;34mconfig\x1b[0m  \x1b[1;34mlogs\x1b[0m  \x1b[1;34mreleases\x1b[0m  deploy.conf  \x1b[1;32mpromote.sh\x1b[0m\r\n";
    s += prompt + "systemctl status app\r\n";
    s += "\x1b[1;32m\xe2\x97\x8f\x1b[0m app.service - Demo application\r\n";
    s += "     Loaded: loaded (enabled)\r\n";
    s += "     Active: \x1b[1;32mactive (running)\x1b[0m; 6 days ago\r\n";
    s += "     Memory: 184.2M\r\n\r\n";
    s += prompt + "tail -n 5 logs/app.log\r\n";
    s += "09:14:02 \x1b[32mINFO \x1b[0m listening on port 8080\r\n";
    s += "09:14:07 \x1b[32mINFO \x1b[0m 12 workers ready\r\n";
    s += "09:20:31 \x1b[33mWARN \x1b[0m slow query (412 ms)\r\n";
    s += "09:20:32 \x1b[32mINFO \x1b[0m cache warmed\r\n";
    s += "09:31:55 \x1b[32mINFO \x1b[0m release 1.4.2 is live\r\n";
    s += prompt;
    return s;
}

QByteArray switchScreen() {
    return QByteArray("\r\nUser Access Verification\r\n\r\ncore-switch-1 (lab) - authorised use only\r\n\r\nUsername: ");
}

// 32 bytes of a key that is not the server's: a host-key "change".
QString fakeEd25519Line(quint16 port) {
    QByteArray blob;
    const auto put = [&blob](const QByteArray& b) {
        const quint32 n = static_cast<quint32>(b.size());
        blob += static_cast<char>(n >> 24);
        blob += static_cast<char>((n >> 16) & 0xff);
        blob += static_cast<char>((n >> 8) & 0xff);
        blob += static_cast<char>(n & 0xff);
        blob += b;
    };
    put("ssh-ed25519");
    put(QByteArray(32, '\x5a'));
    return QStringLiteral("[127.0.0.1]:%1 ssh-ed25519 %2\n").arg(port).arg(QString::fromLatin1(blob.toBase64()));
}

st::ssh::SshSessionConfig sshConfig(quint16 port, st::ssh::AuthMethodKind method, const std::string& keyPath = {}) {
    st::ssh::SshSessionConfig c;
    c.host = "127.0.0.1";
    c.port = port;
    c.username = "tester";
    c.authMethods = {{method, keyPath}};
    c.hostKeyPolicy = st::ssh::HostKeyPolicy::Ask;
    return c;
}

QWidget* findVisible(const QString& objectNameOrEmpty, const std::function<bool(QWidget*)>& pred) {
    for (QWidget* w : QApplication::allWidgets()) {
        if (!w->isVisible()) continue;
        if (!objectNameOrEmpty.isEmpty() && w->objectName() != objectNameOrEmpty) continue;
        if (pred(w)) return w;
    }
    return nullptr;
}

QString knownHostsPath(Env& env) { return env.dir() + QStringLiteral("/data/known_hosts"); }

void writeKnownHosts(Env& env, const QString& text) {
    QDir().mkpath(env.dir() + QStringLiteral("/data"));
    QFile f(knownHostsPath(env));
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write(text.toUtf8());
}

// Opens a modal dialog through `trigger` (which blocks in exec()); the catcher visits it meanwhile.
QWidget* modal(const std::function<void()>& trigger) {
    trigger();
    return nullptr;
}

st::ui::SftpBrowser* sftpBrowser(Env& env, QString* why) {
    const auto existing = env.window().sftpTabs()->findChildren<st::ui::SftpBrowser*>();
    for (auto* b : existing) {
        if (b->isReady()) return b;
    }
    if (env.sshPort(why) == 0) return nullptr;
    env.window().sftp().openForSaved(env.sessionId(QStringLiteral("app-server (SSH)")));
    st::ui::SftpBrowser* browser = nullptr;
    waitFor([&] {
        for (auto* b : env.window().sftpTabs()->findChildren<st::ui::SftpBrowser*>()) {
            if (b->isReady() && !b->directoryModel()->loading() && b->directoryModel()->rowCount() > 0) browser = b;
        }
        return browser != nullptr;
    }, 20000);
    if (browser == nullptr && why != nullptr) *why = QStringLiteral("the SFTP browser did not become ready");
    return browser;
}

}  // namespace

// --------------------------------------------------------------------------------------------- Env

Env::Env(bool firstRun) : m_firstRun(firstRun) {
    QDir().mkpath(m_dir.path() + QStringLiteral("/data"));
    m_settings = std::make_unique<st::app::Settings>(m_dir.filePath(QStringLiteral("settings.ini")));
    auto opened = SessionManager::open(std::filesystem::path(m_dir.filePath(QStringLiteral("data/sessions.db")).toStdWString()),
                                       std::make_shared<st::security::InMemoryCredentialStore>());
    if (!opened.ok()) qFatal("session database: %s", opened.error().message.c_str());
    m_manager = std::move(opened).value();
    if (!firstRun) {
        auto prod = m_manager->createFolder("Production", std::nullopt).value();
        auto lab = m_manager->createFolder("Lab", std::nullopt).value();
        SavedSession ssh;
        ssh.name = "app-server (SSH)";
        ssh.protocol = Protocol::Ssh;
        ssh.folderId = prod.id;
        ssh.description = "Application server, deploy user";
        ssh.ssh.host = "127.0.0.1";
        ssh.ssh.port = 22;  // replaced by the test server's port when it starts
        ssh.ssh.username = "tester";
        ssh.ssh.auth = SshAuthMethod::Password;
        ssh.ssh.hostKeyPolicy = KnownHostPolicy::AcceptNew;
        ssh.ssh.sftpStartPath = "/";
        ssh.favorite = true;
        st::forwarding::ForwardRule web;
        web.id = "6b0d8d0e-2f6a-4cf4-9d55-1d2c3e4f5a61";
        web.name = "web admin";
        web.kind = st::forwarding::ForwardKind::Local;
        web.bindAddress = "127.0.0.1";
        web.bindPort = 18080;
        web.destHost = "intranet.example";
        web.destPort = 80;
        web.enabled = true;
        st::forwarding::ForwardRule socks = web;
        socks.id = "6b0d8d0e-2f6a-4cf4-9d55-1d2c3e4f5a62";
        socks.name = "browser proxy";
        socks.kind = st::forwarding::ForwardKind::Dynamic;
        socks.bindPort = 11080;
        socks.destHost.clear();
        socks.destPort = 0;
        socks.enabled = false;
        ssh.ssh.forwards = {web, socks};
        auto created = m_manager->createSession(ssh);
        if (created.ok()) (void)m_manager->setSecret(created.value().id, st::security::SecureString(kPassword));

        SavedSession telnet;
        telnet.name = "core-switch-1 (Telnet)";
        telnet.protocol = Protocol::Telnet;
        telnet.folderId = lab.id;
        telnet.telnet.host = "127.0.0.1";
        telnet.telnet.port = 23;
        (void)m_manager->createSession(telnet);

        SavedSession raw;
        raw.name = "build-01 log (raw TCP)";
        raw.protocol = Protocol::RawTcp;
        raw.folderId = prod.id;
        raw.raw.host = "127.0.0.1";
        raw.raw.port = 9000;
        raw.raw.receiveLfAsCrLf = true;
        (void)m_manager->createSession(raw);

        SavedSession flaky = raw;
        flaky.name = "flaky-link (raw TCP)";
        flaky.folderId = lab.id;
        flaky.raw.reconnectMode = st::ssh::ReconnectMode::Automatic;
        (void)m_manager->createSession(flaky);

        SavedSession serial;
        serial.name = "router console (COM3)";
        serial.protocol = Protocol::Serial;
        serial.folderId = lab.id;
        serial.serial.port = "COM3";
        serial.serial.baudRate = 115200;
        (void)m_manager->createSession(serial);

        SavedSession local;
        local.name = "PowerShell";
        local.protocol = Protocol::LocalShell;
        local.local.shell = LocalShellKind::WindowsPowerShell;
        (void)m_manager->createSession(local);

        // Phase 14: a local shell whose prompt is fixed text, so no picture shows a folder of this machine.
        SavedSession command;
        command.name = "Command Prompt";
        command.protocol = Protocol::LocalShell;
        command.local.shell = LocalShellKind::Cmd;
        QDir project(m_dir.filePath(QStringLiteral("project")));
        for (const char* f : {"src/main.cpp", "src/parser.cpp", "src/parser.h", "tests/test_parser.cpp", "CMakeLists.txt", "README.md"}) {
            project.mkpath(QFileInfo(QString::fromLatin1(f)).path());
            QFile file(project.filePath(QString::fromLatin1(f)));
            if (file.open(QIODevice::WriteOnly)) file.write("// TODO: handle an empty line\r\n");
        }
        command.local.workingDirectory = QDir::toNativeSeparators(project.path()).toStdString();
        command.local.workingDirMode = st::sessions::WorkingDirMode::Configured;
        command.local.environment = {{"PROMPT", "C:\\project$G"}};
        (void)m_manager->createSession(command);

        Macro deploy;
        deploy.name = "Deploy latest build";
        deploy.description = "Promote the newest build after the prompt appears";
        MacroStep s1;
        s1.kind = MacroStepKind::SendText;
        s1.text = "cd /srv/builds";
        s1.appendEnter = true;
        MacroStep s2;
        s2.kind = MacroStepKind::WaitFor;
        s2.text = R"(\$ $)";
        s2.regex = true;
        s2.timeoutMs = 10000;
        MacroStep s3;
        s3.kind = MacroStepKind::SendText;
        s3.text = "./promote.sh latest";
        s3.appendEnter = true;
        deploy.steps = {s1, s2, s3};
        auto macro = m_manager->createMacro(deploy);
        MacroButton b1;
        b1.label = "uptime";
        b1.action = ButtonAction::SendText;
        b1.sendText = "uptime";
        b1.appendEnter = true;
        (void)m_manager->createButton(b1);
        if (macro.ok()) {
            MacroButton b2;
            b2.label = "Deploy";
            b2.action = ButtonAction::RunMacro;
            b2.macroId = macro.value().id;
            (void)m_manager->createButton(b2);
        }
        MacroButton b3;
        b3.label = "df -h";
        b3.action = ButtonAction::SendText;
        b3.sendText = "df -h";
        b3.appendEnter = true;
        (void)m_manager->createButton(b3);
    }
    m_window = std::make_unique<MainWindow>(*m_settings);
    m_window->setDataDirectory(m_dir.filePath(QStringLiteral("data")));
    m_window->setSessionManager(m_manager.get());
    m_window->resize(1280, 760);
    m_window->show();
    (void)QTest::qWaitForWindowExposed(m_window.get());
    settle(200);
}

Env::~Env() {
    // Close everything the entries opened before the peers and the server go away.
    // Only this environment's windows: another Env (the first-run one) may be alive at the same time.
    for (QWidget* w : QApplication::topLevelWidgets()) {
        if (w == m_window.get() || !w->isVisible()) continue;
        bool ours = false;  // isAncestorOf() stops at window boundaries: walk the parents
        for (QWidget* p = w->parentWidget(); p != nullptr && !ours; p = p->parentWidget()) ours = p == m_window.get();
        if (ours) w->close();
    }
    m_window.reset();
    m_peers.clear();
    m_server.reset();
    m_manager.reset();
}

QString Env::sessionId(const QString& name) const {
    auto list = m_manager->listSessions();
    if (!list.ok()) return {};
    for (const auto& s : list.value()) {
        if (QString::fromStdString(s.name) == name) return QString::fromStdString(s.id);
    }
    return {};
}

QAction* Env::menuAction(const QString& path) const {
    const QStringList parts = path.split(QStringLiteral(" > "));
    for (QAction* top : m_window->menuBar()->actions()) {
        if (top->menu() == nullptr || clean(top->text()) != parts.first()) continue;
        if (parts.size() == 1) return top;
        if (QAction* a = findIn(top->menu(), parts, 1)) return a;
    }
    return nullptr;
}

quint16 Env::sshPort(QString* why) {
    if (m_server) return m_server->port();
    const QString root = m_dir.filePath(QStringLiteral("sftp"));
    QDir().mkpath(root + QStringLiteral("/releases/2026-12"));
    QDir().mkpath(root + QStringLiteral("/logs"));
    const auto put = [&](const QString& rel, qint64 size) {
        QFile f(root + QLatin1Char('/') + rel);
        if (f.open(QIODevice::WriteOnly)) {
            f.resize(size);
        }
    };
    put(QStringLiteral("README.md"), 2'431);
    put(QStringLiteral("deploy.conf"), 812);
    put(QStringLiteral("backup-2026-12-09.tar.gz"), 48'211'004);
    put(QStringLiteral("logs/app.log"), 1'204'551);
    put(QStringLiteral("releases/2026-12/app-1.4.2.zip"), 18'004'112);
    put(QStringLiteral("report.pdf"), 380'211);
    // A passphrase-protected key for the passphrase prompt, authorized on the server.
    {
        const QString keyPath = m_dir.filePath(QStringLiteral("id_gallery"));
        ssh_key key = nullptr;
        if (ssh_pki_generate(SSH_KEYTYPE_ED25519, 0, &key) == SSH_OK) {
            (void)ssh_pki_export_privkey_file(key, "gallery passphrase", nullptr, nullptr, keyPath.toLocal8Bit().constData());
            char* b64 = nullptr;
            if (ssh_pki_export_pubkey_base64(key, &b64) == SSH_OK) {
                QFile auth(m_dir.filePath(QStringLiteral("authorized_keys")));
                if (auth.open(QIODevice::WriteOnly)) auth.write(QByteArray("ssh-ed25519 ") + b64 + " gallery\n");
                ssh_string_free_char(b64);
            }
            ssh_key_free(key);
        }
    }
    {
        QFile screen(m_dir.filePath(QStringLiteral("ssh-screen.txt")));
        if (screen.open(QIODevice::WriteOnly)) screen.write(sshScreen());
    }
    auto server = std::make_unique<sshtest::PyServer>();
    if (!server->start({QStringLiteral("--screen"), m_dir.filePath(QStringLiteral("ssh-screen.txt")), QStringLiteral("--authorized-keys"), m_dir.filePath(QStringLiteral("authorized_keys")),
                        QStringLiteral("--host-key"), m_dir.filePath(QStringLiteral("hostkey")), QStringLiteral("--password"),
                        QString::fromLatin1(kPassword), QStringLiteral("--kbdint"), QStringLiteral("--sftp-root"), root,
                        QStringLiteral("--sftp-delay-ms"), QStringLiteral("15")})) {
        if (why != nullptr) *why = QStringLiteral("the asyncssh test server did not start (python with asyncssh needed)");
        return 0;
    }
    m_server = std::move(server);
    // Point the saved SSH session at it.
    if (auto s = m_manager->getSession(sessionId(QStringLiteral("app-server (SSH)")).toStdString()); s.ok()) {
        auto edited = s.value();
        edited.ssh.port = m_server->port();
        (void)m_manager->updateSession(edited);
    }
    return m_server->port();
}

void Env::prepareWorkspace() {
    if (m_workspaceReady || m_firstRun) return;
    m_workspaceReady = true;
    const auto contentPeer = [](QByteArray screen) {
        return std::make_unique<conntest::MultiPeer>([screen](int, conntest::net::SocketHandle s, conntest::MultiPeer& p) {
            conntest::MultiPeer::sendAll(s, screen);
            p.echo(s);
        });
    };
    const auto pointAt = [this](const QString& name, quint16 port) {
        auto s = m_manager->getSession(sessionId(name).toStdString());
        if (!s.ok()) return;
        auto edited = s.value();
        if (edited.protocol == Protocol::Telnet) edited.telnet.port = port;
        else edited.raw.port = port;
        (void)m_manager->updateSession(edited);
    };
    m_peers.push_back(contentPeer(logScreen()));
    pointAt(QStringLiteral("build-01 log (raw TCP)"), m_peers.back()->port());
    m_peers.push_back(contentPeer(switchScreen()));
    pointAt(QStringLiteral("core-switch-1 (Telnet)"), m_peers.back()->port());
    m_window->openSavedSession(sessionId(QStringLiteral("build-01 log (raw TCP)")), st::ui::Placement::NewTab);
    m_window->openSavedSession(sessionId(QStringLiteral("core-switch-1 (Telnet)")), st::ui::Placement::NewPane);
    settle(800);
    m_window->controller().focusPane(m_window->controller().workspace().paneOrder(m_window->controller().workspace().activeTabId()).front());
    settle(200);
}

// --------------------------------------------------------------------------------------------- runner

QString run(Env& env, const Entry& entry, const std::function<void(QWidget*)>& visit, int timeoutMs) {
    std::set<QWidget*> before;
    for (QWidget* w : QApplication::topLevelWidgets()) {
        if (w->isVisible()) before.insert(w);
    }
    bool visited = false;
    QString problem;
    QTimer catcher;
    catcher.setInterval(40);
    QElapsedTimer clock;
    clock.start();
    // A modal dialog opened by entry.open runs its own event loop; the catcher visits it from inside that loop.
    QObject::connect(&catcher, &QTimer::timeout, [&] {
        if (visited) return;
        QWidget* found = QApplication::activeModalWidget();
        if (found == nullptr || before.count(found) != 0) {
            for (QWidget* w : QApplication::topLevelWidgets()) {
                if (w->isVisible() && before.count(w) == 0 && qobject_cast<QDialog*>(w) != nullptr) found = w;
            }
        }
        if (found == nullptr || before.count(found) != 0) {
            if (clock.elapsed() > timeoutMs) {
                problem = QStringLiteral("no window appeared within %1 ms").arg(timeoutMs);
                visited = true;
                if (QWidget* m = QApplication::activeModalWidget()) m->close();
            }
            return;
        }
        visited = true;
        catcher.stop();
        (void)QTest::qWaitForWindowExposed(found);
        settle(250);  // layout, polish, fonts at the final scale
        QPointer<QWidget> guard(found);
        visit(found);
        if (guard && guard->isVisible()) {
            if (auto* d = qobject_cast<QDialog*>(guard.data())) d->reject();
            else guard->close();
        }
    });
    catcher.start();
    QWidget* direct = entry.open(env);
    if (direct != nullptr && !visited) {
        visited = true;
        catcher.stop();
        settle(250);
        visit(direct);
        if (entry.close) entry.close(env);
    } else {
        waitFor([&] { return visited; }, timeoutMs + 2000);
        if (!visited) problem = QStringLiteral("nothing was visited");
    }
    catcher.stop();
    settle(100);
    return problem;
}

// --------------------------------------------------------------------------------------------- entries

std::vector<Entry> entries() {
    std::vector<Entry> out;
    const auto add = [&out](QString name, QString what, bool dialog, std::function<QWidget*(Env&)> open, bool needsServer = false) {
        Entry e;
        e.name = std::move(name);
        e.what = std::move(what);
        e.dialog = dialog;
        e.open = std::move(open);
        e.needsServer = needsServer;
        out.push_back(std::move(e));
    };

    add(QStringLiteral("main-window"), QStringLiteral("Main window: sessions, button bar, a raw TCP pane split with a Telnet pane"), false, [](Env& env) -> QWidget* {
        env.prepareWorkspace();
        return &env.window();
    });
    add(QStringLiteral("main-window-first-run"), QStringLiteral("Main window on a first start (no saved sessions)"), false,
        [](Env& env) -> QWidget* { return &env.window(); });
    out.back().firstRun = true;
    add(QStringLiteral("sessions-dock"), QStringLiteral("Sessions dock with folders and favourites"), false, [](Env& env) -> QWidget* {
        env.prepareWorkspace();
        for (auto* d : env.window().findChildren<QDockWidget*>()) {
            if (d->windowTitle() == QStringLiteral("Sessions")) return d;
        }
        return nullptr;
    });
    add(QStringLiteral("button-bar"), QStringLiteral("Button bar with global buttons"), false, [](Env& env) -> QWidget* {
        env.prepareWorkspace();
        return env.window().buttonBar();
    });
    // Phase 14: the README's first picture. Every name in it is invented (see sshScreen and the Command Prompt session).
    add(QStringLiteral("main-window-ssh"), QStringLiteral("Main window: an SSH session next to a local shell"), false, [](Env& env) -> QWidget* {
        if (env.sshPort() == 0) return nullptr;
        auto& controller = env.window().controller();
        const auto shows = [&](const QString& text) {
            for (auto* v : env.window().findChildren<st::ui::TerminalView*>()) {
                if (v->isVisible() && v->visibleText().contains(text)) return true;
            }
            return false;
        };
        env.window().openSavedSession(env.sessionId(QStringLiteral("app-server (SSH)")), st::ui::Placement::NewTab);
        if (!waitFor([&] { return shows(QStringLiteral("release 1.4.2 is live")); }, 20000)) return nullptr;
        env.window().openSavedSession(env.sessionId(QStringLiteral("Command Prompt")), st::ui::Placement::NewPane);
        if (!waitFor([&] { return shows(QStringLiteral("C:\\project>")); }, 20000)) return nullptr;
        const auto panes = controller.workspace().paneOrder(controller.workspace().activeTabId());
        const auto type = [&](const char* line) { controller.routeKeyboardInput(panes.back(), QByteArray(line) + '\r'); };
        type("title Command Prompt& cls");
        settle(500);
        type("dir /b src");
        settle(500);
        type("findstr /n TODO src\\parser.cpp");
        settle(500);
        type("echo Ready to build.");
        if (!waitFor([&] { return shows(QStringLiteral("Ready to build.")); }, 10000)) return nullptr;
        settle(500);
        controller.focusPane(panes.front());
        settle(300);
        return &env.window();
    }, true);
    out.back().close = [](Env& env) {  // the next entries expect the earlier tabs in front
        auto& controller = env.window().controller();
        controller.closeTab(controller.workspace().activeTabId());
        settle(500);
    };
    // Phase 13: the first tab when its shell cannot be started (error and shell chooser instead of the demo).
    add(QStringLiteral("shell-not-found"), QStringLiteral("A local shell that could not be started: the message and another shell to pick"), false,
        [](Env& env) -> QWidget* {
            env.window().openFirstLocalShell(QStringLiteral("C:\\Tools\\missing-shell.exe"));
            st::ui::PaneFrame* frame = nullptr;
            waitFor([&] {
                for (auto* f : env.window().findChildren<st::ui::PaneFrame*>()) {
                    if (f->shellBar()->isVisible()) frame = f;
                }
                return frame != nullptr;
            }, 10000);
            settle(500);  // the message is parsed into the terminal
            return frame;
        });
    out.back().close = [](Env& env) {  // the next entries expect the earlier tabs in front
        for (auto* f : env.window().findChildren<st::ui::PaneFrame*>()) {
            if (f->shellBar()->isVisible()) env.window().controller().closePane(f->paneId());
        }
        settle(300);
    };
    // Phase 15: a second window whose tabs show every mark and some colours.
    add(QStringLiteral("second-window-marks"), QStringLiteral("Second window: tabs with state, new output, idle, colours; panes with headers"), false,
        [](Env& env) -> QWidget* {
            auto& controller = env.window().controller();
            env.prepareWorkspace();  // in the first window, with the peers behind the sessions
            QWidget* other = env.window().app().newWindow();
            const auto colour = [&env](const QString& name, TabColor c) {
                auto s = env.manager().getSession(env.sessionId(name).toStdString());
                if (!s.ok()) return;
                auto edited = s.value();
                edited.tabColor = c;
                (void)env.manager().updateSession(edited);
            };
            colour(QStringLiteral("build-01 log (raw TCP)"), TabColor::Orange);
            colour(QStringLiteral("flaky-link (raw TCP)"), TabColor::Red);
            const auto quiet = controller.openLoopback();
            controller.renameTab(controller.workspace().pane(*quiet)->tab, QStringLiteral("quiet console"));
            const auto busy = controller.openLoopback();
            controller.renameTab(controller.workspace().pane(*busy)->tab, QStringLiteral("build log"));
            env.window().controller().openSaved(env.sessionId(QStringLiteral("flaky-link (raw TCP)")));
            const auto left = controller.openLoopback();
            controller.terminal(*left)->session()->feedNow(logScreen());
            const auto right = controller.openLoopback(st::ui::Placement::NewPane);
            controller.terminal(*right)->session()->feedNow(switchScreen());
            settle(800);
            const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
            controller.updateMarks(now);
            controller.updateMarks(now + 25 * 60000);       // everything has been quiet for 25 minutes ...
            controller.terminal(*busy)->transport()->write("build finished\r\n");
            settle(200);
            controller.updateMarks(now + 26 * 60000);       // ... and the build log has new output
            return other;
        });
    out.back().close = [](Env& env) {
        for (auto* w : env.window().app().windows()) {
            if (w != &env.window()) env.window().controller().closeWindow(w->windowId());
        }
        settle(300);
    };
    add(QStringLiteral("not-encrypted-strip"), QStringLiteral("Telnet pane with the permanent 'not encrypted' strip"), false, [](Env& env) -> QWidget* {
        env.prepareWorkspace();
        for (auto* f : env.window().findChildren<st::ui::PaneFrame*>()) {
            for (auto* l : f->findChildren<QLabel*>()) {
                if (l->isVisible() && l->text().contains(QStringLiteral("encrypted"), Qt::CaseInsensitive)) return f;
            }
        }
        return nullptr;
    });
    add(QStringLiteral("send-bar"), QStringLiteral("A paste that is sent line by line, waiting for the prompt"), false, [](Env& env) -> QWidget* {
        env.prepareWorkspace();
        static std::unique_ptr<conntest::MultiPeer> device;
        device = std::make_unique<conntest::MultiPeer>([](int, conntest::net::SocketHandle s, conntest::MultiPeer& p) {
            conntest::MultiPeer::sendAll(s, "core-switch-1#");
            p.echo(s);
        });
        st::sessions::SavedSession s;
        s.name = "switch, line by line";
        s.protocol = st::sessions::Protocol::RawTcp;
        s.raw.host = "127.0.0.1";
        s.raw.port = device->port();
        s.sendPacing.prompt = "core-switch-1(config)#";
        s.sendPacing.promptTimeoutMs = 600000;
        const auto created = env.manager().createSession(s);
        if (!created.ok()) return nullptr;
        env.window().openSavedSession(QString::fromStdString(created.value().id), st::ui::Placement::NewTab);
        auto& c = env.window().controller();
        const auto pane = c.workspace().activePane();
        waitFor([&] { return c.terminal(pane)->status() == st::workspace::PaneStatus::Running; }, 10000);
        c.routePasteInput(pane, QStringLiteral("interface GigabitEthernet0/1\ndescription uplink\nno shutdown\n"));
        QWidget* bar = nullptr;
        waitFor([&] { return (bar = findVisible(QStringLiteral("sendBar"), [](QWidget*) { return true; })) != nullptr; }, 5000);
        return bar != nullptr ? &env.window() : nullptr;
    });
    out.back().close = [](Env& env) { env.window().controller().closeActivePane(); };
    add(QStringLiteral("reconnect-bar"), QStringLiteral("Pane whose connection dropped: automatic reconnect countdown"), false, [](Env& env) -> QWidget* {
        env.prepareWorkspace();
        static std::unique_ptr<conntest::MultiPeer> dropper;
        dropper = std::make_unique<conntest::MultiPeer>([](int, conntest::net::SocketHandle s, conntest::MultiPeer&) {
            conntest::MultiPeer::sendAll(s, "link up, closing in a moment\r\n");
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
        });
        auto s = env.manager().getSession(env.sessionId(QStringLiteral("flaky-link (raw TCP)")).toStdString());
        if (!s.ok()) return nullptr;
        auto edited = s.value();
        edited.raw.port = dropper->port();
        (void)env.manager().updateSession(edited);
        env.window().openSavedSession(QString::fromStdString(edited.id), st::ui::Placement::NewTab);
        QWidget* bar = nullptr;
        waitFor([&] {
            bar = findVisible(QStringLiteral("reconnectBar"), [](QWidget*) { return true; });
            return bar != nullptr;
        }, 10000);
        if (bar == nullptr) return nullptr;
        settle(300);
        QWidget* frame = bar->parentWidget();
        return frame != nullptr ? frame : bar;
    });
    out.back().close = [](Env& env) { env.window().action(st::ui::ActionId::CloseTab)->trigger(); };

    // Session editor per protocol (Sessions dock > Edit).
    for (const auto& [file, session] : std::vector<std::pair<QString, QString>>{
             {QStringLiteral("session-editor-ssh"), QStringLiteral("app-server (SSH)")},
             {QStringLiteral("session-editor-telnet"), QStringLiteral("core-switch-1 (Telnet)")},
             {QStringLiteral("session-editor-rawtcp"), QStringLiteral("build-01 log (raw TCP)")},
             {QStringLiteral("session-editor-serial"), QStringLiteral("router console (COM3)")},
             {QStringLiteral("session-editor-local"), QStringLiteral("PowerShell")}}) {
        add(file, QStringLiteral("Session editor: ") + session, true, [session](Env& env) -> QWidget* {
            auto* browser = env.window().findChild<st::ui::SessionBrowser*>();
            const QModelIndex index = browser->model()->indexOf(env.sessionId(session).toStdString());
            browser->view()->setCurrentIndex(browser->model() == browser->view()->model() ? index : QModelIndex());
            if (!browser->view()->currentIndex().isValid()) {
                // The view may sit behind a filter model: select by matching the display text.
                const auto hits = browser->view()->model()->match(browser->view()->model()->index(0, 0), Qt::DisplayRole, session, 1,
                                                                  Qt::MatchContains | Qt::MatchRecursive);
                if (!hits.isEmpty()) browser->view()->setCurrentIndex(hits.first());
            }
            return modal([browser] { browser->editSelected(); });
        });
    }
    add(QStringLiteral("session-editor-new-ssh"), QStringLiteral("Sessions > New SSH Session..."), true, [](Env& env) -> QWidget* {
        QAction* a = env.menuAction(QStringLiteral("Sessions > New SSH Session..."));
        return a != nullptr ? modal([a] { a->trigger(); }) : nullptr;
    });
    add(QStringLiteral("quick-connect"), QStringLiteral("File > Quick Connect (SSH)"), true, [](Env& env) -> QWidget* {
        return modal([&env] { env.window().action(st::ui::ActionId::QuickConnect)->trigger(); });
    });
    add(QStringLiteral("quick-connect-serial"), QStringLiteral("Quick Connect, serial port"), true, [](Env& env) -> QWidget* {
        return modal([&env] {
            st::ui::QuickConnectDialog d(&env.window());
            d.setKind(st::ui::QuickConnectDialog::Kind::Serial);
            d.exec();
        });
    });

    // SSH prompts from real connections to the asyncssh server.
    add(QStringLiteral("host-key-new"), QStringLiteral("Unknown host key"), true, [](Env& env) -> QWidget* {
        const quint16 port = env.sshPort();
        if (port == 0) return nullptr;
        writeKnownHosts(env, {});
        env.window().openSsh(sshConfig(port, st::ssh::AuthMethodKind::Password));
        return nullptr;  // the prompt opens from the connection's worker: the catcher finds it
    }, true);
    out.back().close = {};
    add(QStringLiteral("host-key-changed"), QStringLiteral("Changed host key (rejected by default)"), true, [](Env& env) -> QWidget* {
        const quint16 port = env.sshPort();
        if (port == 0) return nullptr;
        writeKnownHosts(env, fakeEd25519Line(port));
        env.window().openSsh(sshConfig(port, st::ssh::AuthMethodKind::Password));
        return nullptr;
    }, true);
    add(QStringLiteral("password-prompt"), QStringLiteral("Password prompt"), true, [](Env& env) -> QWidget* {
        const quint16 port = env.sshPort();
        if (port == 0) return nullptr;
        writeKnownHosts(env, {});
        auto c = sshConfig(port, st::ssh::AuthMethodKind::Password);
        c.hostKeyPolicy = st::ssh::HostKeyPolicy::AcceptNew;
        env.window().openSsh(c);
        return nullptr;
    }, true);
    add(QStringLiteral("keyboard-interactive-prompt"), QStringLiteral("Keyboard-interactive prompt (verification code)"), true, [](Env& env) -> QWidget* {
        const quint16 port = env.sshPort();
        if (port == 0) return nullptr;
        auto c = sshConfig(port, st::ssh::AuthMethodKind::KeyboardInteractive);
        c.hostKeyPolicy = st::ssh::HostKeyPolicy::AcceptNew;
        env.window().openSsh(c);
        return nullptr;
    }, true);
    add(QStringLiteral("passphrase-prompt"), QStringLiteral("Key passphrase prompt"), true, [](Env& env) -> QWidget* {
        const quint16 port = env.sshPort();
        if (port == 0) return nullptr;
        const QString keyPath = env.dir() + QStringLiteral("/id_gallery");  // written and authorized by sshPort()
        auto c = sshConfig(port, st::ssh::AuthMethodKind::PublicKey, keyPath.toStdString());
        c.hostKeyPolicy = st::ssh::HostKeyPolicy::AcceptNew;
        env.window().openSsh(c);
        return nullptr;
    }, true);

    add(QStringLiteral("sftp-browser"), QStringLiteral("SFTP dock: listing and two uploads in progress"), false, [](Env& env) -> QWidget* {
        QString why;
        st::ui::SftpBrowser* b = sftpBrowser(env, &why);
        if (b == nullptr) return nullptr;
        const QString local = env.dir() + QStringLiteral("/upload");
        QDir().mkpath(local);
        for (const char* name : {"dataset-a.bin", "dataset-b.bin"}) {
            QFile f(local + QLatin1Char('/') + QLatin1String(name));
            if (f.open(QIODevice::WriteOnly)) f.resize(64LL * 1024 * 1024);
        }
        b->dropLocalPaths({local + QStringLiteral("/dataset-a.bin"), local + QStringLiteral("/dataset-b.bin")});
        settle(1500);
        return env.window().sftpDock();
    }, true);
    add(QStringLiteral("sftp-conflict-question"), QStringLiteral("Transfer question: the file exists (SFTP upload)"), true, [](Env& env) -> QWidget* {
        st::ui::SftpBrowser* b = sftpBrowser(env, nullptr);
        if (b == nullptr) return nullptr;
        const QString local = env.dir() + QStringLiteral("/conflict");
        QDir().mkpath(local);
        QFile f(local + QStringLiteral("/README.md"));
        if (f.open(QIODevice::WriteOnly)) f.write("new readme\n");
        f.close();
        return modal([b, local] { b->dropLocalPaths({local + QStringLiteral("/README.md")}); });
    }, true);
    add(QStringLiteral("zmodem-offer"), QStringLiteral("Transfer question: ZMODEM detected in the terminal"), true, [](Env& env) -> QWidget* {
        return modal([&env] { (void)st::ui::TerminalTransferDialogs::defaults(&env.window()).confirmDetected(true); });
    });
    add(QStringLiteral("zmodem-file-question"), QStringLiteral("Transfer question: receive a file that exists"), true, [](Env& env) -> QWidget* {
        return modal([&env] {
            (void)st::ui::TerminalTransferDialogs::defaults(&env.window()).confirmFile(QStringLiteral("report-2026-12.pdf"), 1'482'110, true,
                                                                                       env.dir());
        });
    });
    add(QStringLiteral("forwarding-dock"), QStringLiteral("Port Forwarding dock with two rules"), false, [](Env& env) -> QWidget* {
        if (env.sshPort() == 0) return nullptr;
        env.window().forwarding().openForSaved(env.sessionId(QStringLiteral("app-server (SSH)")));
        settle(1500);
        return env.window().forwardingDock();
    }, true);
    add(QStringLiteral("forward-rule"), QStringLiteral("Forwarding rule editor"), true, [](Env& env) -> QWidget* {
        st::forwarding::ForwardRule r;
        r.name = "database";
        r.kind = st::forwarding::ForwardKind::Local;
        r.bindAddress = "127.0.0.1";
        r.bindPort = 15432;
        r.destHost = "db.internal";
        r.destPort = 5432;
        return modal([&env, r] {
            st::ui::ForwardRuleDialog d(r, &env.window());
            d.exec();
        });
    });
    // Phase 15 part 3.
    add(QStringLiteral("connect-bar"), QStringLiteral("Connect bar with suggestions: saved sessions and a recent host"), false, [](Env& env) -> QWidget* {
        env.prepareWorkspace();
        auto* bar = env.window().findChild<st::ui::ConnectBar*>();
        if (bar == nullptr) return nullptr;
        if (!bar->isVisible()) env.window().action(st::ui::ActionId::ToggleConnectBar)->trigger();
        bar->field()->setText(QStringLiteral("deploy@app-server.example:2222"));
        settle(200);
        return bar;
    });
    out.back().close = [](Env& env) {
        env.window().findChild<st::ui::ConnectBar*>()->field()->clear();
        settle(100);
    };
    add(QStringLiteral("save-snapshot"), QStringLiteral("File > Save Snapshot..."), true, [](Env& env) -> QWidget* {
        env.prepareWorkspace();
        return modal([&env] { env.window().action(st::ui::ActionId::SaveSnapshot)->trigger(); });
    });
    add(QStringLiteral("manage-snapshots"), QStringLiteral("File > Manage Snapshots..."), true, [](Env& env) -> QWidget* {
        env.prepareWorkspace();
        for (const char* name : {"Morning checks", "Release night"}) (void)env.manager().saveSnapshot(name, st::workspace::toJson(env.window().controller().snapshotWorkspace()));
        return modal([&env] { env.window().action(st::ui::ActionId::ManageSnapshots)->trigger(); });
    });
    add(QStringLiteral("auto-sessions"), QStringLiteral("Sessions > Startup > Auto Sessions..."), true, [](Env& env) -> QWidget* {
        (void)env.manager().saveSnapshot("Morning checks", st::workspace::toJson(env.window().controller().snapshotWorkspace()));
        QAction* a = env.menuAction(QStringLiteral("Sessions > Startup > Auto Sessions..."));
        return a != nullptr ? modal([a] { a->trigger(); }) : nullptr;
    });
    // Phase 15 part 4.
    add(QStringLiteral("active-sessions"), QStringLiteral("Active Sessions dock: every open pane of every window"), false, [](Env& env) -> QWidget* {
        env.prepareWorkspace();
        if (env.window().activeSessionsDock()->isHidden()) env.window().action(st::ui::ActionId::ToggleActiveSessions)->trigger();
        settle(500);
        env.window().activeSessions()->refresh();
        return env.window().activeSessionsDock();
    });
    out.back().close = [](Env& env) {
        env.window().action(st::ui::ActionId::ToggleActiveSessions)->trigger();
        settle(100);
    };
    // Phase 16 part 4: commands.
    const auto commandFolder = [](Env& env) {
        for (const auto& f : env.manager().listCommandFolders().value()) {
            if (f.name == "Network") return f.id;
        }
        const auto folder = env.manager().createCommandFolder("Network").value();
        for (const auto& [label, text, target] :
             {std::tuple{"show version", "show version", CommandTarget::Active}, {"save configuration", "copy running-config startup-config", CommandTarget::Choose},
              {"uplink, two lines", "interface Gi0/1\nno shutdown", CommandTarget::Window}}) {
            MacroButton b;
            b.label = label;
            b.sendText = text;
            b.appendEnter = true;
            b.folderId = folder.id;
            b.target = target;
            (void)env.manager().createButton(b);
        }
        return folder.id;
    };
    add(QStringLiteral("command-manager"), QStringLiteral("Command Manager dock: folders, commands and macros"), false, [commandFolder](Env& env) -> QWidget* {
        env.prepareWorkspace();
        (void)commandFolder(env);
        if (env.window().commandManagerDock()->isHidden()) env.window().action(st::ui::ActionId::ToggleCommandManager)->trigger();
        settle(500);
        return env.window().commandManagerDock();
    });
    out.back().close = [](Env& env) {
        env.window().action(st::ui::ActionId::ToggleCommandManager)->trigger();
        settle(100);
    };
    add(QStringLiteral("two-button-bars"), QStringLiteral("Two folders of commands shown as button bars"), false, [commandFolder](Env& env) -> QWidget* {
        env.prepareWorkspace();
        env.window().setButtonBars({kButtonBarFolderId, commandFolder(env)});
        settle(300);
        return &env.window();
    });
    out.back().close = [](Env& env) {
        env.window().setButtonBars({kButtonBarFolderId});
        settle(100);
    };
    const auto openCommandWindow = [](Env& env) {
        env.prepareWorkspace();
        if (env.window().commandWindowDock()->isHidden()) env.window().action(st::ui::ActionId::ToggleCommandWindow)->trigger();
        env.window().commandWindowDock()->raise();
        auto* w = env.window().commandWindow();
        w->editor()->setPlainText(QStringLiteral("interface GigabitEthernet0/1\ndescription uplink\nno shutdown"));
        w->setTo(st::ui::CommandWindow::To::All);
        settle(400);
        return w;
    };
    const auto closeCommandWindow = [](Env& env) {
        env.window().commandWindow()->setImmediate(false);
        env.window().commandWindow()->setTo(st::ui::CommandWindow::To::Active);
        env.window().action(st::ui::ActionId::ToggleCommandWindow)->trigger();
        settle(100);
    };
    add(QStringLiteral("command-window"), QStringLiteral("Command Window: three lines for every session"), false, [openCommandWindow](Env& env) -> QWidget* {
        (void)openCommandWindow(env);
        return env.window().commandWindowDock();
    });
    out.back().close = closeCommandWindow;
    add(QStringLiteral("command-window-keys"), QStringLiteral("Command Window: every key goes out at once"), false, [openCommandWindow](Env& env) -> QWidget* {
        auto* w = openCommandWindow(env);
        w->confirmSeveral = [](int) { return true; };
        env.window().activateWindow();
        w->setImmediate(true);
        settle(200);
        return &env.window();
    });
    out.back().close = closeCommandWindow;
    add(QStringLiteral("command-targets"), QStringLiteral("A command for this window: its targets and the broadcast warning"), true, [](Env& env) -> QWidget* {
        env.prepareWorkspace();
        MacroButton b;
        b.label = "uplink";
        b.sendText = "show interfaces status";
        b.target = CommandTarget::AllWindows;
        return modal([&env, b] { env.window().buttonBar()->trigger(b); });
    });
    // Phase 16 part 5: text files.
    add(QStringLiteral("send-text-file"), QStringLiteral("File Transfer > Send Text File...: what is about to be typed"), true, [](Env& env) -> QWidget* {
        env.prepareWorkspace();
        const QString path = env.dir() + QStringLiteral("/switch-config.txt");
        QFile f(path);
        if (f.open(QIODevice::WriteOnly)) f.write("configure terminal\ninterface GigabitEthernet0/1\n description uplink\n no shutdown\nend\nwrite memory\n");
        f.close();
        return modal([&env, path] {
            st::ui::SendFileDialog d(path, QStringLiteral("core-switch-1"), {}, &env.window());
            d.exec();
        });
    });
    add(QStringLiteral("receive-into-file"), QStringLiteral("File Transfer > Receive into File..."), true, [](Env& env) -> QWidget* {
        env.prepareWorkspace();
        return modal([&env] {
            st::ui::ReceiveFileDialog d(env.dir() + QStringLiteral("/core-switch-1.txt"), QStringLiteral("core-switch-1"), &env.window());
            d.exec();
        });
    });
    add(QStringLiteral("receiving-bar"), QStringLiteral("A pane whose output goes into a file"), false, [](Env& env) -> QWidget* {
        env.prepareWorkspace();
        auto& c = env.window().controller();
        if (!c.startCapture(c.workspace().activePane(), env.dir() + QStringLiteral("/output.txt"), true)) return nullptr;
        settle(700);
        return &env.window();
    });
    out.back().close = [](Env& env) {
        auto& c = env.window().controller();
        c.stopCapture(c.workspace().activePane());
        settle(300);
    };
    const auto credentialSet = [](Env& env) {
        if (const auto sets = env.manager().listCredentialSets(); sets.ok() && !sets.value().empty()) return sets.value().front();
        st::sessions::CredentialSet set;
        set.name = "Web team";
        set.username = "deploy";
        return env.manager().createCredentialSet(set).value();
    };
    add(QStringLiteral("credential-sets"), QStringLiteral("Sessions > Credential Sets..."), true, [credentialSet](Env& env) -> QWidget* {
        (void)credentialSet(env);
        return modal([&env] { env.window().openCredentialSets(); });
    });
    add(QStringLiteral("credential-set-editor"), QStringLiteral("Credential set editor"), true, [credentialSet](Env& env) -> QWidget* {
        return modal([&env, credentialSet] { st::ui::CredentialSetEditor(env.manager(), credentialSet(env), &env.window()).exec(); });
    });
    add(QStringLiteral("edit-several-sessions"), QStringLiteral("Sessions > Edit Several Sessions..., two settings checked"), true, [](Env& env) -> QWidget* {
        return modal([&env] {
            auto all = env.manager().listSessions();
            st::ui::BulkEditDialog d(env.manager(), all.ok() ? all.value() : std::vector<SavedSession>{}, &env.window());
            d.check(st::sessions::BulkField::TabColor)->setChecked(true);
            d.check(st::sessions::BulkField::Reconnect)->setChecked(true);
            d.exec();
        });
    });
    add(QStringLiteral("default-session"), QStringLiteral("Sessions > Default Session..."), true, [](Env& env) -> QWidget* {
        return modal([&env] { env.window().sessionBrowser()->editDefaultSession(); });
    });
    add(QStringLiteral("csv-import"), QStringLiteral("Sessions > Import from > Delimited Text (CSV)...: what the columns are"), true, [](Env& env) -> QWidget* {
        return modal([&env] {
            const QByteArray csv = "Name;Group;Address;Port;Login;Password;Notes\n"
                                   "web-1;Production/Web;web-1.example;22;deploy;not-shown;front end\n"
                                   "db-1;Production/Database;db-1.example;2200;;not-shown;\n";
            st::ui::DelimitedImportDialog(QStringLiteral("hosts.csv"), csv, SavedSession{}, &env.window()).exec();
        });
    });
    // Phase 15 part 5.
    add(QStringLiteral("lock-dialog"), QStringLiteral("File > Lock Session..."), true, [](Env& env) -> QWidget* {
        env.prepareWorkspace();
        return modal([&env] { env.window().openLockDialog(st::ui::LockScope::Pane); });
    });
    const auto lockAndWait = [](Env& env, st::ui::LockScope scope, bool hide) {
        auto& c = env.window().controller();
        bool done = false;
        const auto ready = [&done](const QString&) { done = true; };
        if (scope == st::ui::LockScope::Pane) c.locks().lockPanes({c.workspace().activePane()}, st::security::SecureString("gallery"), hide, ready);
        else c.locks().lockWindow(env.window().windowId(), st::security::SecureString("gallery"), hide, ready);
        waitFor([&done] { return done; }, 10000);
        settle(300);
    };
    const auto unlockAgain = [](Env& env, st::ui::LockScope scope) {
        auto& c = env.window().controller();
        bool done = false;
        c.locks().unlock(scope, scope == st::ui::LockScope::Pane ? c.workspace().activePane() : env.window().windowId(), st::security::SecureString("gallery"),
                         [&done](const QString&) { done = true; });
        waitFor([&done] { return done; }, 10000);
        settle(300);
    };
    add(QStringLiteral("locked-pane"), QStringLiteral("A locked pane next to an open one"), false, [lockAndWait](Env& env) -> QWidget* {
        env.prepareWorkspace();
        lockAndWait(env, st::ui::LockScope::Pane, true);
        return &env.window();
    });
    out.back().close = [unlockAgain](Env& env) { unlockAgain(env, st::ui::LockScope::Pane); };
    add(QStringLiteral("locked-window"), QStringLiteral("A locked window, output hidden"), false, [lockAndWait](Env& env) -> QWidget* {
        env.prepareWorkspace();
        lockAndWait(env, st::ui::LockScope::Window, true);
        return &env.window();
    });
    out.back().close = [unlockAgain](Env& env) { unlockAgain(env, st::ui::LockScope::Window); };
    add(QStringLiteral("locked-window-readable"), QStringLiteral("A locked window whose output can be read"), false, [lockAndWait](Env& env) -> QWidget* {
        env.prepareWorkspace();
        lockAndWait(env, st::ui::LockScope::Window, false);
        return &env.window();
    });
    out.back().close = [unlockAgain](Env& env) { unlockAgain(env, st::ui::LockScope::Window); };
    add(QStringLiteral("scratchpad"), QStringLiteral("Scratchpad with its find bar"), false, [](Env& env) -> QWidget* {
        env.prepareWorkspace();
        const auto pane = env.window().controller().openScratchpad();
        if (!pane) return nullptr;
        st::ui::Scratchpad* pad = env.window().controller().scratchpad(*pane);
        pad->editor()->setPlainText(QStringLiteral("# Release night\n\nsystemctl status app\njournalctl -u app --since today\n\nRoll back: deploy --version 1.4.1\n"));
        pad->openFind();
        pad->findEdit()->setText(QStringLiteral("app"));
        (void)pad->findNext();
        settle(200);
        return &env.window();
    });
    out.back().close = [](Env& env) {
        auto& c = env.window().controller();
        if (st::ui::Scratchpad* pad = c.scratchpad(c.workspace().activePane())) pad->askUnsaved = [] { return st::ui::Scratchpad::Answer::Discard; };
        c.closePane(c.workspace().activePane());
        settle(200);
    };
    add(QStringLiteral("profiles"), QStringLiteral("Sessions > Terminal Profiles..."), true, [](Env& env) -> QWidget* {
        QAction* a = env.menuAction(QStringLiteral("Sessions > Terminal Profiles..."));
        return a != nullptr ? modal([a] { a->trigger(); }) : nullptr;
    });
    add(QStringLiteral("shortcuts"), QStringLiteral("Edit > Keyboard Shortcuts..."), true, [](Env& env) -> QWidget* {
        QAction* a = env.menuAction(QStringLiteral("Edit > Keyboard Shortcuts..."));
        return a != nullptr ? modal([a] { a->trigger(); }) : nullptr;
    });
    add(QStringLiteral("palette"), QStringLiteral("Command palette"), true, [](Env& env) -> QWidget* {
        env.prepareWorkspace();
        return modal([&env] { env.window().action(st::ui::ActionId::CommandPalette)->trigger(); });
    });
    add(QStringLiteral("options"), QStringLiteral("Tools > Options..."), true, [](Env& env) -> QWidget* {
        return modal([&env] { env.window().openOptions(); });
    });
    add(QStringLiteral("about"), QStringLiteral("Help > About SecureTerminal"), true, [](Env& env) -> QWidget* {
        return modal([&env] { env.window().showAbout(); });
    });
#ifdef ST_HAVE_SSH
    add(QStringLiteral("key-generator"), QStringLiteral("Tools > Generate SSH Key..."), true, [](Env& env) -> QWidget* {
        return modal([&env] { env.window().openKeyGenerator(); });
    });
    {
        // The dialog after a key was made (fingerprint, public key, install row). The key goes to a temporary folder
        // that is removed when the entry closes.
        static std::unique_ptr<QTemporaryDir> keyDir;
        Entry e;
        e.name = QStringLiteral("key-generator-result");
        e.what = QStringLiteral("Generate SSH Key: the new key with fingerprint and public key");
        e.dialog = true;
        e.open = [](Env&) -> QWidget* {
            keyDir = std::make_unique<QTemporaryDir>();
            auto* dialog = new st::ui::KeyGenDialog({{QStringLiteral("1"), QStringLiteral("build server")}});
            dialog->pathEdit()->setText(QDir::toNativeSeparators(keyDir->filePath(QStringLiteral("id_ed25519"))));
            dialog->commentEdit()->setText(QStringLiteral("alice@workstation"));
            dialog->passphraseEdit()->setText(QStringLiteral("gallery passphrase"));
            dialog->confirmEdit()->setText(QStringLiteral("gallery passphrase"));
            QSignalSpy done(dialog, &st::ui::KeyGenDialog::generationFinished);
            dialog->generate();
            done.wait(60000);
            dialog->show();
            return dialog;
        };
        e.close = [](Env&) {
            for (QWidget* w : QApplication::topLevelWidgets()) {
                if (auto* d = qobject_cast<st::ui::KeyGenDialog*>(w)) d->deleteLater();  // not WA_DeleteOnClose: the checks still use its widgets after Esc
            }
            keyDir.reset();
        };
        out.push_back(std::move(e));
    }
    // Phase 13: the questions about edited remote files.
    add(QStringLiteral("remote-file-changed"), QStringLiteral("Edit remote file: the file changed on the server"), true, [](Env& env) -> QWidget* {
        return modal([&env] {
            st::ui::RemoteEditManager m(&env.window());
            (void)m.hooks().remoteChanged(QStringLiteral("/srv/app/deploy.conf"));
        });
    });
    {
        static const QList<st::ui::UnsavedEdit> sample = {
            {QStringLiteral("app-server (SSH)"), QStringLiteral("/srv/app/deploy.conf"), QString(), QStringLiteral("deploy.conf"), true},
            {QStringLiteral("app-server (SSH)"), QStringLiteral("/etc/nginx/sites-available/default"), QString(), QStringLiteral("default"), true}};
        add(QStringLiteral("unsaved-edits-question"), QStringLiteral("Closing with edited files that were not uploaded"), true, [](Env& env) -> QWidget* {
            QMessageBox* box = st::ui::askAboutUnsavedEdits(&env.window(), sample, QString(), [](const st::ui::UnsavedEditsAnswer&) {});
            box->setAttribute(Qt::WA_DeleteOnClose, false);  // the checks still use its widgets after Esc
            box->setObjectName(QStringLiteral("galleryEditsBox"));
            return box;
        });
        out.back().close = [](Env& env) {
            for (QMessageBox* b : env.window().findChildren<QMessageBox*>(QStringLiteral("galleryEditsBox"))) b->deleteLater();
        };
        add(QStringLiteral("recovered-edits"), QStringLiteral("At start: edited files an earlier run did not upload"), true, [](Env& env) -> QWidget* {
            QList<st::ui::UnsavedEdit> files = sample;
            files.push_back({QString(), QString(), QString(), QStringLiteral("notes.txt"), false});
            QMessageBox* box = st::ui::offerRecoveredEdits(&env.window(), files);
            box->setAttribute(Qt::WA_DeleteOnClose, false);
            box->setObjectName(QStringLiteral("galleryEditsBox"));
            return box;
        });
        out.back().close = out[out.size() - 2].close;
    }
#endif
    add(QStringLiteral("recovered-scratchpads"), QStringLiteral("At start: scratchpads that were not saved when Windows ended the session"), true, [](Env& env) -> QWidget* {
        (void)st::ui::writeScratchpadRecovery(env.dir() + QStringLiteral("/data"), {{QStringLiteral("D:/notes/deployment.md"), {QStringLiteral("# Deployment\n"), false, false}},
                                                                                  {QString(), {QStringLiteral("ask Dana about the certificate\n"), false, false}}});
        QMessageBox* box = env.window().offerScratchpadRecovery();
        if (box != nullptr) box->setAttribute(Qt::WA_DeleteOnClose, false);
        return box;
    });
    out.back().close = [](Env& env) {
        st::ui::removeScratchpadRecovery(st::ui::readScratchpadRecovery(env.dir() + QStringLiteral("/data")));
        for (QMessageBox* b : env.window().findChildren<QMessageBox*>(QStringLiteral("scratchpadRecovery"))) b->deleteLater();
    };
    add(QStringLiteral("about-notices"), QStringLiteral("About > Third-Party Notices"), true, [](Env& env) -> QWidget* {
        auto* about = new st::ui::AboutDialog(&env.window());
        about->setAttribute(Qt::WA_DeleteOnClose);
        about->show();
        QAbstractButton* notices = nullptr;
        for (auto* b : about->findChildren<QAbstractButton*>()) {
            if (b->text().contains(QStringLiteral("Notices"))) notices = b;
        }
        if (notices == nullptr) {
            about->close();
            return nullptr;
        }
        QTimer::singleShot(0, notices, &QAbstractButton::click);  // the viewer is modal over About
        QTimer::singleShot(30000, about, &QWidget::close);
        return nullptr;
    });
    out.back().close = {};
    add(QStringLiteral("macro-editor"), QStringLiteral("Macro editor"), true, [](Env& env) -> QWidget* {
        auto macros = env.manager().listMacros();
        if (!macros.ok() || macros.value().empty()) return nullptr;
        return modal([&env, m = macros.value().front()] {
            st::ui::MacroEditorDialog d(env.manager(), m, QString(), &env.window());
            d.exec();
        });
    });
    add(QStringLiteral("macro-manager"), QStringLiteral("Terminal > Macros > Manage Macros and Buttons..."), true, [](Env& env) -> QWidget* {
        return modal([&env] { env.window().openMacroManager(); });
    });
    add(QStringLiteral("button-editor"), QStringLiteral("Button editor"), true, [](Env& env) -> QWidget* {
        auto buttons = env.manager().listButtons();
        if (!buttons.ok() || buttons.value().empty()) return nullptr;
        return modal([&env, b = buttons.value().front()] {
            st::ui::ButtonEditorDialog d(env.manager(), b, std::nullopt, &env.window());
            d.exec();
        });
    });
    add(QStringLiteral("openssh-import"), QStringLiteral("File > Import OpenSSH Configuration... (sample file)"), true, [](Env& env) -> QWidget* {
        const QString path = env.dir() + QStringLiteral("/ssh_config");
        QFile f(path);
        if (f.open(QIODevice::WriteOnly)) {
            f.write("Host bastion\n  HostName bastion.example.org\n  User ops\n  IdentityFile ~/.ssh/id_ed25519\n\n"
                    "Host app-*\n  User deploy\n\nHost app-1\n  HostName 10.0.4.11\n  ProxyJump bastion\n  LocalForward 15432 db.internal:5432\n");
        }
        f.close();
        return modal([&env, path] {
            st::ui::OpenSshImportDialog d(env.manager(), path, &env.window());
            d.exec();
        });
    });
    add(QStringLiteral("session-import"), QStringLiteral("Sessions > Import Sessions... (preview)"), true, [](Env& env) -> QWidget* {
        const QByteArray json = R"({"format":"securet-sessions","version":3,"folders":[],"sessions":[{"name":"imported-host","protocol":"ssh","ssh":{"host":"imported.example.org","port":22,"username":"admin"}}]})";
        auto parsed = parseExport(json);
        if (!parsed.bundle) return nullptr;
        return modal([&env, bundle = *parsed.bundle] {
            st::ui::SessionImportDialog d(env.manager(), bundle, &env.window());
            d.exec();
        });
    });
    add(QStringLiteral("start-logging"), QStringLiteral("Terminal > Start Logging (warning and options)"), true, [](Env& env) -> QWidget* {
        env.prepareWorkspace();
        return modal([&env] { env.window().action(st::ui::ActionId::StartLogging)->trigger(); });
    });
    add(QStringLiteral("rename-tab"), QStringLiteral("Tab > Rename Tab..."), true, [](Env& env) -> QWidget* {
        env.prepareWorkspace();
        return modal([&env] { env.window().action(st::ui::ActionId::RenameTab)->trigger(); });
    });
    return out;
}

}  // namespace gallery
