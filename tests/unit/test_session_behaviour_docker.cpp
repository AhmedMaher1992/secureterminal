// Phase 9 part 4: session behaviour against Linux OpenSSH in Docker: environment variables (AcceptEnv ST_*), a startup
// command, and logon actions (order, saved secret, timeout, cancel, never broadcast). Skips (visibly) without Docker.
#include <QLabel>
#include <QPushButton>
#include <QtTest>
#include <filesystem>

#include "security/InMemoryCredentialStore.h"
#include "sessions/SessionManager.h"
#include "ssh_fixture.h"
#include "terminal/TerminalSession.h"
#include "ui/ActiveTerminal.h"
#include "ui/LogonRunner.h"
#include "ui/WorkspaceController.h"
#include "ui/WorkspaceView.h"

using namespace sshtest;
using st::sessions::LogonAction;
using st::sessions::LogonSendKind;
using st::sessions::SavedSession;
using st::ui::LogonRunner;
using st::workspace::PaneId;
using st::workspace::PaneStatus;

class TestSessionBehaviourDocker : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    std::optional<KeyPair> m_key;
    DockerSshd m_srv;
    std::shared_ptr<st::security::InMemoryCredentialStore> m_store;
    std::unique_ptr<st::sessions::SessionManager> m_manager;
    int m_n = 0;

    SavedSession base(const std::string& name) {
        SavedSession s;
        s.name = name + std::to_string(++m_n);
        s.protocol = st::sessions::Protocol::Ssh;
        s.ssh.host = "127.0.0.1";
        s.ssh.port = m_srv.port();
        s.ssh.username = "tester";
        s.ssh.auth = st::sessions::SshAuthMethod::PublicKey;
        s.ssh.privateKeyPath = m_key->privatePath.toStdString();
        s.ssh.hostKeyPolicy = st::sessions::KnownHostPolicy::AcceptNew;
        return s;
    }
    SavedSession create(const SavedSession& s) {
        auto r = m_manager->createSession(s);
        if (!r.ok()) qWarning() << r.error().message.c_str();
        return r.value();
    }
    static LogonAction step(std::string expect, std::string send, bool regex = false, int timeoutMs = 15000) {
        LogonAction a;
        a.expect = std::move(expect);
        a.sendText = std::move(send);
        a.regex = regex;
        a.timeoutMs = timeoutMs;
        return a;
    }

    struct Ws {
        QTemporaryDir data;
        st::ui::WorkspaceController c;
        st::ui::WorkspaceView v{c};
        explicit Ws(st::sessions::SessionManager* m) {
            c.setSessionManager(m);
            c.setDataDirectory(data.path());
            v.resize(1100, 600);
            v.show();
        }
        ~Ws() {
            c.shutdown();
            c.destroyAllTerminals();
        }
        const st::term::Terminal& term(PaneId p) const { return c.terminal(p)->session()->terminal(); }
        bool running(PaneId p) const { return c.terminal(p) && c.terminal(p)->status() == PaneStatus::Running; }
    };

private slots:
    void initTestCase() {
        QString why;
        if (!DockerSshd::available(&why)) QSKIP(qPrintable("Docker session-behaviour tests need Docker: " + why));
        QVERIFY(m_dir.isValid());
        m_key = generateKey(m_dir.path(), "behaviour_ed25519", "ed25519");
        QVERIFY(m_key);
        QVERIFY(m_srv.start(*m_key));
        m_store = std::make_shared<st::security::InMemoryCredentialStore>();
        auto opened = st::sessions::SessionManager::open(std::filesystem::path(m_dir.path().toStdWString()) / L"b.db", m_store);
        QVERIFY(opened.ok());
        m_manager = std::move(opened).value();
    }
    void cleanupTestCase() {
        m_srv.stop();
        m_manager.reset();
    }

    void environmentIsSentAndRefusalsAreReported() {
        auto s = base("env");
        s.ssh.environment = {{"ST_GREETING", "hello from SecureTerminal"}, {"FOO_NOT_ACCEPTED", "x"}};
        const auto saved = create(s);
        Ws w(m_manager.get());
        const PaneId p = *w.c.openSaved(QString::fromStdString(saved.id));
        QTRY_VERIFY_WITH_TIMEOUT(w.running(p), 30000);
        QTRY_VERIFY2_WITH_TIMEOUT(screenContainsWrapped(w.term(p), "FOO_NOT_ACCEPTED"), screenText(w.term(p)).c_str(), 10000);  // the notice names it
        QVERIFY(!screenContains(w.term(p), "ST_GREETING ("));
        w.c.terminal(p)->session()->sendText("echo \"[$ST_GREETING][${FOO_NOT_ACCEPTED-unset}]\"\r");
        QTRY_VERIFY2_WITH_TIMEOUT(screenContains(w.term(p), "[hello from SecureTerminal][unset]"), screenText(w.term(p)).c_str(), 15000);
    }

    void startupCommandRunsInsteadOfTheShell() {
        auto s = base("startup");
        s.ssh.startupCommand = "echo STARTUP_$((2+3)) $SHELL_LEVEL_MARKER; sleep 1; exit 3";
        const auto saved = create(s);
        Ws w(m_manager.get());
        const PaneId p = *w.c.openSaved(QString::fromStdString(saved.id));
        QTRY_VERIFY_WITH_TIMEOUT(screenContains(w.term(p), "STARTUP_5"), 30000);
        QTRY_COMPARE_WITH_TIMEOUT(w.c.terminal(p)->status(), PaneStatus::Disconnected, 20000);
        // The message is queued for the terminal before the status changes, and parsed afterwards.
        QTRY_VERIFY2_WITH_TIMEOUT(screenContains(w.term(p), "exit status 3"), screenText(w.term(p)).c_str(), 10000);
    }

    void logonActionsRunInOrderWithTheSavedSecretAndAreNotBroadcast() {
        auto s = base("logon");
        LogonAction secret;
        secret.expect = "STEP1_2";
        secret.sendKind = LogonSendKind::SavedSecret;
        s.ssh.logonActions = {step(R"(\$ $)", "echo STEP1_$((1+1))", true), secret, step("SECRET_WAS_SENT", "echo DONE_$((6*7))")};
        auto saved = create(s);
        // The "secret" is a harmless command here so the test can see that the saved value was typed.
        QVERIFY(m_manager->setSecret(saved.id, st::security::SecureString("echo SECRET_WAS_SENT")).ok());
        auto other = create(base("bystander"));
        Ws w(m_manager.get());
        const PaneId bystander = *w.c.openSaved(QString::fromStdString(other.id));
        QTRY_VERIFY_WITH_TIMEOUT(w.running(bystander), 30000);
        w.c.setBroadcastMode(st::ui::BroadcastMode::EntireWorkspace);
        const PaneId p = *w.c.openSaved(QString::fromStdString(saved.id));
        QTRY_VERIFY_WITH_TIMEOUT(w.running(p), 30000);
        QTRY_VERIFY2_WITH_TIMEOUT(screenContains(w.term(p), "DONE_42"), screenText(w.term(p)).c_str(), 30000);
        QVERIFY(screenContains(w.term(p), "STEP1_2"));
        QVERIFY(screenContains(w.term(p), "SECRET_WAS_SENT"));
        QCOMPARE(w.c.logonRunner(p)->state(), LogonRunner::State::Done);
        QVERIFY(w.v.frameFor(p)->logonBar()->isHidden());
        QTest::qWait(500);
        QVERIFY2(!screenContains(w.term(bystander), "STEP1") && !screenContains(w.term(bystander), "SECRET_WAS_SENT"),
                 "logon actions must never be broadcast");
        w.c.setBroadcastMode(st::ui::BroadcastMode::Disabled);
    }

    void firstTimeoutStopsTheScriptVisibly() {
        auto s = base("timeout");
        s.ssh.logonActions = {step(R"(\$ $)", "echo FIRST_$((3+4))", true), step("NEVER_APPEARS_XYZ", "echo SHOULD_NOT_RUN", false, 1500),
                              step("", "echo ALSO_NOT")};
        const auto saved = create(s);
        Ws w(m_manager.get());
        const PaneId p = *w.c.openSaved(QString::fromStdString(saved.id));
        QTRY_VERIFY_WITH_TIMEOUT(w.running(p), 30000);
        QTRY_COMPARE_WITH_TIMEOUT(w.c.logonRunner(p) ? w.c.logonRunner(p)->state() : LogonRunner::State::Idle, LogonRunner::State::TimedOut, 20000);
        QVERIFY(screenContains(w.term(p), "FIRST_7"));
        auto* bar = w.v.frameFor(p)->logonBar();
        QVERIFY(!bar->isHidden());
        QVERIFY2(w.v.frameFor(p)->logonText()->text().contains("2 of 3"), qPrintable(w.v.frameFor(p)->logonText()->text()));
        QTRY_VERIFY_WITH_TIMEOUT(screenContains(w.term(p), "did not appear"), 5000);  // also noted in the terminal
        QTest::qWait(1000);
        QVERIFY(!screenContains(w.term(p), "SHOULD_NOT_RUN") && !screenContains(w.term(p), "ALSO_NOT"));
    }

    void cancelFromThePane() {
        auto s = base("cancel");
        s.ssh.logonActions = {step("NEVER_EVER", "echo NO", false, 60000)};
        const auto saved = create(s);
        Ws w(m_manager.get());
        const PaneId p = *w.c.openSaved(QString::fromStdString(saved.id));
        QTRY_VERIFY_WITH_TIMEOUT(w.running(p) && w.c.logonRunner(p) != nullptr, 30000);
        QTRY_VERIFY_WITH_TIMEOUT(!w.v.frameFor(p)->logonBar()->isHidden(), 5000);
        w.v.frameFor(p)->logonCancel()->click();
        QCOMPARE(w.c.logonRunner(p)->state(), LogonRunner::State::Cancelled);
        QVERIFY(w.v.frameFor(p)->logonText()->text().contains("cancelled"));
    }
};

QTEST_MAIN(TestSessionBehaviourDocker)
#include "test_session_behaviour_docker.moc"
