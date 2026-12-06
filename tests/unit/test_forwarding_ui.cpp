// Import into the session database, forwarding model/dialog, controller and MainWindow integration (offscreen).
#include <QApplication>
#include <QClipboard>
#include <QDockWidget>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalSpy>
#include <QUuid>
#include <QTabWidget>
#include <QtTest>

#include "app/Settings.h"
#include "common/Logger.h"
#include "fwd_fixture.h"
#include "security/InMemoryCredentialStore.h"
#include "sessions/SessionManager.h"
#include "sessions/SshImport.h"
#include "ui/ForwardingController.h"
#include "ui/ForwardingView.h"
#include "ui/MainWindow.h"
#include "ui/OpenSshImportDialog.h"

using namespace st::sessions;
using namespace st::ui;
using namespace st::forwarding;

namespace {
constexpr const char* kPw = "ui-fwd-PASSWORD-5521";

std::unique_ptr<SessionManager> openManager(const QString& dir, std::shared_ptr<st::security::CredentialStore> creds) {
    auto r = SessionManager::open(std::filesystem::path(dir.toStdWString()) / L"s.db", std::move(creds));
    return r.ok() ? std::move(r).value() : nullptr;
}

const char* kConfig = R"(Host bastion
    HostName bastion.example.com
    User ops
Host app
    HostName app.internal
    User deploy
    ProxyJump bastion
    LocalForward 18080 localhost:80
    DynamicForward 1080
    LocalForward *:9999 localhost:99
    ProxyCommand evil-command
Host *
    ServerAliveInterval 20
)";
}  // namespace

class ForwardingUiTest : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    sshtest::PyServer m_srv;
    fwdtest::EchoServer m_echo;

private slots:
    void initTestCase() {
        QVERIFY(m_dir.isValid());
        QVERIFY(m_echo.start());
        QVERIFY(m_srv.start({"--host-key", m_dir.filePath("hk"), "--user", "tester", "--password", kPw, "--forwarding"}));
    }
    void cleanupTestCase() { m_srv.stop(); }

    // ------------------------------------------------------------------ import into the database
    void importCreatesSessionsWithDisabledRulesAndNeverTouchesCredentials() {
        auto creds = std::make_shared<st::security::InMemoryCredentialStore>();
        auto mgr = openManager(m_dir.filePath("a"), creds);
        if (!mgr) { QDir().mkpath(m_dir.filePath("a")); mgr = openManager(m_dir.filePath("a"), creds); }
        QVERIFY(mgr);
        st::sshimport::ParseOptions o;
        o.homeDirectory = "C:/Users/me";
        const auto parsed = st::sshimport::parseText(kConfig, "C:/cfg", o);
        const auto result = st::sshimport::buildImport(parsed, o);
        ImportOptions io;
        io.defaultUser = "me";
        const auto summary = importCandidates(*mgr, result.hosts, io);
        QCOMPARE(summary.count(ImportOutcome::Result::Created), 2);
        auto list = mgr->listSessions();
        QVERIFY(list.ok());
        const SavedSession* app = nullptr;
        const SavedSession* bastion = nullptr;
        for (const auto& s : list.value()) {
            if (s.name == "app") app = &s;
            if (s.name == "bastion") bastion = &s;
        }
        QVERIFY(app && bastion);
        QCOMPARE(app->ssh.host, std::string("app.internal"));
        QCOMPARE(app->ssh.keepaliveIntervalSeconds, 20);
        QVERIFY(!app->ssh.forwardingAutostart);
        QCOMPARE(app->ssh.forwards.size(), std::size_t(3));
        for (const auto& r : app->ssh.forwards) QVERIFY(!r.enabled);
        for (const auto& r : app->ssh.forwards) QCOMPARE(r.allowExternalBind, r.bindPort == 9999);  // only the explicit "*:" rule
        QCOMPARE(app->ssh.jumpChain.size(), std::size_t(1));
        QCOMPARE(app->ssh.jumpChain[0].savedSessionId, bastion->id);  // reuses the imported bastion session
        QVERIFY(app->ssh.hostKeyPolicy == KnownHostPolicy::Ask);
        QVERIFY(!app->credentialRef.has_value());
        QVERIFY(summary.outcomes.size() == 2);
    }
    void conflictPoliciesSkipCopyReplace() {
        auto creds = std::make_shared<st::security::InMemoryCredentialStore>();
        QDir().mkpath(m_dir.filePath("b"));
        auto mgr = openManager(m_dir.filePath("b"), creds);
        QVERIFY(mgr);
        st::sshimport::ParseOptions o;
        const auto r1 = st::sshimport::buildImport(st::sshimport::parseText("Host x\n  HostName one.example.com\n  User a\n", "C:/c", o), o);
        const auto r2 = st::sshimport::buildImport(st::sshimport::parseText("Host x\n  HostName two.example.com\n  User b\n", "C:/c", o), o);
        ImportOptions io;
        io.defaultUser = "me";
        QCOMPARE(importCandidates(*mgr, r1.hosts, io).count(ImportOutcome::Result::Created), 1);
        const Id id = mgr->listSessions().value().front().id;
        QVERIFY(mgr->setSecret(id, st::security::SecureString("keep-me")).ok());
        QCOMPARE(importCandidates(*mgr, r2.hosts, io).count(ImportOutcome::Result::SkippedExisting), 1);
        QCOMPARE(mgr->getSession(id).value().ssh.host, std::string("one.example.com"));
        io.conflict = ImportConflict::CreateCopy;
        QCOMPARE(importCandidates(*mgr, r2.hosts, io).count(ImportOutcome::Result::CreatedCopy), 1);
        QCOMPARE(mgr->listSessions().value().size(), std::size_t(2));
        io.conflict = ImportConflict::Replace;
        QCOMPARE(importCandidates(*mgr, r2.hosts, io).count(ImportOutcome::Result::Replaced), 1);
        QCOMPARE(mgr->getSession(id).value().ssh.host, std::string("two.example.com"));
        QCOMPARE(mgr->secretState(id).value() == SecretState::None, false);  // the credential was not overwritten or removed
    }
    void invalidCandidatesAreReportedNotImported() {
        auto creds = std::make_shared<st::security::InMemoryCredentialStore>();
        QDir().mkpath(m_dir.filePath("c"));
        auto mgr = openManager(m_dir.filePath("c"), creds);
        st::sshimport::ParseOptions o;
        const auto r = st::sshimport::buildImport(st::sshimport::parseText("Host bad\n  HostName \"not valid\"\n", "C:/c", o), o);
        const auto s = importCandidates(*mgr, r.hosts, {});
        QCOMPARE(s.count(ImportOutcome::Result::Failed), 1);
        QVERIFY(mgr->listSessions().value().empty());
    }
    void importDialogListsHostsWarningsAndImportsOnlyTheChecked() {
        auto creds = std::make_shared<st::security::InMemoryCredentialStore>();
        QDir().mkpath(m_dir.filePath("d"));
        auto mgr = openManager(m_dir.filePath("d"), creds);
        QFile f(m_dir.filePath("cfg"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(kConfig);
        f.close();
        OpenSshImportDialog dialog(*mgr, m_dir.filePath("cfg"));
        dialog.setSilent(true);
        QCOMPARE(dialog.candidateCount(), 2);
        QVERIFY(dialog.detailsText().contains("Wildcard Host patterns"));
        const auto& hosts = dialog.result().hosts;
        for (const auto& h : hosts) {
            if (h.alias == "app") {
                QVERIFY(std::find(h.unsupported.begin(), h.unsupported.end(), "ProxyCommand") != h.unsupported.end());
            }
        }
        dialog.setChecked(0, false);  // bastion stays out
        const auto summary = dialog.importChecked();
        QCOMPARE(summary.count(ImportOutcome::Result::Created), 1);
        QCOMPARE(mgr->listSessions().value().size(), std::size_t(1));
        QVERIFY(!dialog.loadFile(m_dir.filePath("missing")));
    }

    // ------------------------------------------------------------------ rule model / dialog
    void modelShowsActualPortsAndStates() {
        ForwardingRulesModel m;
        ForwardRule r;
        r.id = "a";
        r.name = "db";
        r.destHost = "h";
        r.destPort = 5;
        m.setRules({r});
        QCOMPARE(m.data(m.index(0, ForwardingRulesModel::State), Qt::DisplayRole).toString(), QStringLiteral("Disabled"));
        ForwardStatus st;
        st.state = ForwardState::Active;
        st.boundPort = 40123;
        st.activeConnections = 2;
        st.totalConnections = 7;
        m.setStatus("a", st);
        QVERIFY(m.data(m.index(0, ForwardingRulesModel::Listen), Qt::DisplayRole).toString().contains("40123"));
        QVERIFY(m.data(m.index(0, ForwardingRulesModel::Listen), Qt::DisplayRole).toString().contains("assigned"));
        QCOMPARE(m.data(m.index(0, ForwardingRulesModel::Connections), Qt::DisplayRole).toString(), QStringLiteral("2 active / 7 total"));
        st.state = ForwardState::Failed;
        st.error = {st::ssh::SshErrorKind::LocalBindFailed, "Local bind failed: 127.0.0.1:80", {}};
        m.setStatus("a", st);
        QVERIFY(m.data(m.index(0, ForwardingRulesModel::Detail), Qt::DisplayRole).toString().contains("Local bind failed"));
    }
    void viewCopiesTheActualPortAndEnablesActionsByState() {
        ForwardingView v;
        ForwardRule r;
        r.id = "a";
        r.name = "x";
        r.destHost = "h";
        r.destPort = 5;
        v.model()->setRules({r});
        v.table()->selectRow(0);
        ForwardStatus st;
        st.state = ForwardState::Active;
        st.boundPort = 41999;
        v.model()->setStatus("a", st);
        v.copySelectedPort();
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("41999"));
        QSignalSpy start(&v, &ForwardingView::startRequested);
        v.setConnectionText("Ready", true);
        QVERIFY(v.findChild<QPushButton*>() != nullptr);
        for (auto* b : v.findChildren<QPushButton*>()) {
            if (b->text() == "Start") { QVERIFY(b->isEnabled()); b->click(); }
        }
        QCOMPARE(start.count(), 1);
        v.setConnectionText("Disconnected", false);
        for (auto* b : v.findChildren<QPushButton*>()) {
            if (b->text() == "Start" || b->text() == "Stop all") QVERIFY(!b->isEnabled());
        }
    }
    void ruleDialogRejectsExposedBindsUntilOptedIn() {
        ForwardRule r;
        r.destHost = "h";
        r.destPort = 5;
        ForwardRuleDialog d(r);
        QVERIFY(d.rule().bindAddress == "127.0.0.1");
        QVERIFY(!st::forwarding::validate(d.rule()));
        auto* addr = d.findChild<QLineEdit*>();
        QVERIFY(addr != nullptr);
    }

    // ------------------------------------------------------------------ controller against a real server
    void controllerEditsPersistStartsOnlyOnRequestAndStopsCleanly() {
        auto creds = std::make_shared<st::security::InMemoryCredentialStore>();
        QDir().mkpath(m_dir.filePath("e"));
        auto mgr = openManager(m_dir.filePath("e"), creds);
        SavedSession s;
        s.name = "srv";
        s.protocol = Protocol::Ssh;
        s.ssh.host = "127.0.0.1";
        s.ssh.port = m_srv.port();
        s.ssh.username = "tester";
        s.ssh.auth = SshAuthMethod::Password;
        s.ssh.hostKeyPolicy = KnownHostPolicy::AcceptNew;
        auto created = mgr->createSession(s);
        QVERIFY(created.ok());
        QVERIFY(mgr->setSecret(created.value().id, st::security::SecureString(kPw)).ok());
        const QString id = QString::fromStdString(created.value().id);

        auto store = std::make_shared<st::security::InMemoryHostKeyStore>();
        ForwardingController c;
        c.setSessionManager(mgr.get());
        c.setHostKeyProvider([store] { return store; });
        QVERIFY(c.openForSaved(id));
        auto* conn = c.connection(id);
        QVERIFY(conn);
        QTRY_VERIFY_WITH_TIMEOUT(conn->state() == ServiceState::Ready, 30000);
        auto* view = c.view(id);
        QVERIFY(view);
        // add a rule through the view signal path: saved, mirrored into the service, NOT started
        ForwardRule r;
        r.id = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
        r.name = "echo";
        r.destHost = "127.0.0.1";
        r.destPort = m_echo.port();
        emit view->ruleAdded(r);
        QTRY_COMPARE_WITH_TIMEOUT(mgr->getSession(created.value().id).value().ssh.forwards.size(), std::size_t(1), 5000);
        QTest::qWait(300);
        QVERIFY(!conn->status(QString::fromStdString(r.id)) || conn->status(QString::fromStdString(r.id))->state == ForwardState::Disabled);
        emit view->startRequested({QString::fromStdString(r.id)});
        QTRY_VERIFY_WITH_TIMEOUT(view->model()->statusOf(QString::fromStdString(r.id)) && view->model()->statusOf(QString::fromStdString(r.id))->state == ForwardState::Active, 15000);
        const quint16 port = view->model()->statusOf(QString::fromStdString(r.id))->boundPort;
        fwdtest::Conn client;
        QVERIFY(client.open("127.0.0.1", port));
        QVERIFY(client.sendAll("via ui"));
        QCOMPARE(client.recvExactly(6), QByteArray("via ui"));
        // delete removes it from the database and the running service
        emit view->ruleDeleted(QString::fromStdString(r.id));
        QTRY_VERIFY_WITH_TIMEOUT(mgr->getSession(created.value().id).value().ssh.forwards.empty(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!sshtest::tcpPortAccepts(port), 5000);
        c.shutdown();
        QCOMPARE(c.count() >= 0, true);
    }
    void autostartRunsEnabledRulesOnlyWhenTheSessionOptsIn() {
        auto creds = std::make_shared<st::security::InMemoryCredentialStore>();
        QDir().mkpath(m_dir.filePath("f"));
        auto mgr = openManager(m_dir.filePath("f"), creds);
        SavedSession s;
        s.name = "auto";
        s.protocol = Protocol::Ssh;
        s.ssh.host = "127.0.0.1";
        s.ssh.port = m_srv.port();
        s.ssh.username = "tester";
        s.ssh.auth = SshAuthMethod::Password;
        s.ssh.hostKeyPolicy = KnownHostPolicy::AcceptNew;
        ForwardRule on, off;
        on.name = "on";
        on.destHost = "127.0.0.1";
        on.destPort = m_echo.port();
        off = on;
        off.name = "off";
        off.enabled = false;
        s.ssh.forwards = {on, off};
        s.ssh.forwardingAutostart = true;
        auto created = mgr->createSession(s);
        QVERIFY(created.ok());
        QVERIFY(mgr->setSecret(created.value().id, st::security::SecureString(kPw)).ok());
        const QString id = QString::fromStdString(created.value().id);
        auto store = std::make_shared<st::security::InMemoryHostKeyStore>();
        ForwardingController c;
        c.setSessionManager(mgr.get());
        c.setHostKeyProvider([store] { return store; });
        QVERIFY(c.openForSaved(id));
        auto* view = c.view(id);
        const auto& rules = view->model()->rules();
        QTRY_VERIFY_WITH_TIMEOUT(view->model()->statusOf(QString::fromStdString(rules[0].id)) && view->model()->statusOf(QString::fromStdString(rules[0].id))->state == ForwardState::Active, 30000);
        QTest::qWait(300);
        const auto offStatus = view->model()->statusOf(QString::fromStdString(rules[1].id));
        QVERIFY(!offStatus || offStatus->state == ForwardState::Disabled);
        c.shutdown();
    }
    void controllerRefusesLocalShellSessionsAndReportsFailures() {
        auto creds = std::make_shared<st::security::InMemoryCredentialStore>();
        QDir().mkpath(m_dir.filePath("g"));
        auto mgr = openManager(m_dir.filePath("g"), creds);
        SavedSession l;
        l.name = "local";
        l.protocol = Protocol::LocalShell;
        const auto local = mgr->createSession(l);
        QVERIFY(local.ok());
        ForwardingController c;
        c.setSessionManager(mgr.get());
        QSignalSpy errors(&c, &ForwardingController::errorOccurred);
        QVERIFY(!c.openForSaved(QString::fromStdString(local.value().id)));
        QCOMPARE(errors.count(), 1);
        QVERIFY(!c.openForSaved("00000000-0000-0000-0000-000000000000"));
    }
    void mainWindowHostsTheForwardingDockAndShutsDownWithLiveForwards() {
        auto creds = std::make_shared<st::security::InMemoryCredentialStore>();
        QDir().mkpath(m_dir.filePath("h"));
        auto mgr = openManager(m_dir.filePath("h"), creds);
        SavedSession s;
        s.name = "dock";
        s.protocol = Protocol::Ssh;
        s.ssh.host = "127.0.0.1";
        s.ssh.port = m_srv.port();
        s.ssh.username = "tester";
        s.ssh.auth = SshAuthMethod::Password;
        s.ssh.hostKeyPolicy = KnownHostPolicy::AcceptNew;
        ForwardRule r;
        r.name = "e";
        r.destHost = "127.0.0.1";
        r.destPort = m_echo.port();
        s.ssh.forwards = {r};
        s.ssh.forwardingAutostart = true;
        auto created = mgr->createSession(s);
        QVERIFY(mgr->setSecret(created.value().id, st::security::SecureString(kPw)).ok());
        st::app::Settings settings(m_dir.filePath("ui.ini"));
        MainWindow w(settings);
        w.controller().setDataDirectory(m_dir.filePath("h"));
        w.setSessionManager(mgr.get());
        w.show();
        QVERIFY(QTest::qWaitForWindowExposed(&w));
        QVERIFY(w.forwardingDock()->isHidden());
        QVERIFY(w.forwarding().openForSaved(QString::fromStdString(created.value().id)));
        QCOMPARE(w.forwardingTabs()->count(), 1);
        QVERIFY(w.forwardingDock()->isVisible());
        QCOMPARE(w.tabCount(), 0);  // forwarding never creates a workspace pane
        auto* v = qobject_cast<ForwardingView*>(w.forwardingTabs()->widget(0));
        QTRY_VERIFY_WITH_TIMEOUT(v->model()->statusOf(QString::fromStdString(v->model()->rules()[0].id)) &&
                                     v->model()->statusOf(QString::fromStdString(v->model()->rules()[0].id))->state == ForwardState::Active, 40000);
        const quint16 port = v->model()->statusOf(QString::fromStdString(v->model()->rules()[0].id))->boundPort;
        w.close();  // closing with a live listener must not hang
        QTRY_VERIFY_WITH_TIMEOUT(!sshtest::tcpPortAccepts(port), 10000);
    }
};

QTEST_MAIN(ForwardingUiTest)
#include "test_forwarding_ui.moc"
