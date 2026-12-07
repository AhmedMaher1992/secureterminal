// Phase 9 part 2: automatic reconnect against a real Linux OpenSSH server in Docker. The container is stopped and
// started, paused, given new host keys or a different authorized key, and its session processes are killed, while
// terminal panes (through WorkspaceController and its connect queue), an SFTP browser and a forwarding connection react.
// The whole suite skips (visibly) without Docker.
#include <QApplication>
#include <QInputDialog>
#include <QPushButton>
#include <QtTest>
#include <filesystem>

#include "fwd_fixture.h"
#include "security/InMemoryCredentialStore.h"
#include "sessions/SessionManager.h"
#include "sftp/SftpConnection.h"
#include "ssh_fixture.h"
#include "terminal/TerminalSession.h"
#include "ui/ActiveTerminal.h"
#include "ui/ForwardingController.h"
#include "ui/ForwardingView.h"
#include "ui/ReconnectScheduler.h"
#include "ui/SftpBrowser.h"
#include "ui/SftpController.h"
#include "ui/WorkspaceController.h"
#include "ui/WorkspaceView.h"

using namespace sshtest;
using namespace fwdtest;
using namespace std::chrono_literals;
using st::sessions::Protocol;
using st::sessions::SavedSession;
using st::sessions::SessionManager;
using st::ssh::ReconnectMode;
using st::ui::ActiveTerminal;
using st::ui::ReconnectScheduler;
using st::ui::WorkspaceController;
using st::ui::WorkspaceView;
using st::workspace::PaneId;
using st::workspace::PaneStatus;
using Phase = ReconnectScheduler::Phase;

namespace {

constexpr int kEchoPort = 7000;

st::ssh::ReconnectSettings testTiming() {
    st::ssh::ReconnectSettings t;
    t.initialDelay = 500ms;
    t.maxDelay = 2000ms;
    t.factor = 2.0;
    t.jitter = 0.25;
    return t;
}

std::string lineText(const st::term::Terminal& t, std::int64_t id) {
    std::vector<st::term::Cell> scratch;
    bool wrapped = false;
    std::string out;
    for (const auto& c : t.line(id, scratch, wrapped)) {
        if (!c.isContinuation()) st::term::appendCellText(out, c, t.clusters());
    }
    return out;
}

/// Screen and history: what the user can scroll back to.
bool everShown(const st::term::Terminal& t, const std::string& needle) {
    for (std::int64_t id = t.firstLine(); id < t.endLine(); ++id) {
        if (lineText(t, id).find(needle) != std::string::npos) return true;
    }
    return false;
}

int acceptedLogins(const DockerSshd& c) {
    const DockerResult logs = docker({"logs", c.name()}, 10000);
    return static_cast<int>((logs.out + logs.err).count("Accepted publickey for tester"));
}

bool startEcho(const DockerSshd& c) {
    if (!c.exec(QString("setsid nc -lk -p %1 -e cat >/dev/null 2>&1 < /dev/null &").arg(kEchoPort)).ok()) return false;
    for (int i = 0; i < 50; ++i) {
        if (c.exec(QString("nc -z 127.0.0.1 %1").arg(kEchoPort)).ok()) return true;
        QThread::msleep(100);
    }
    return false;
}

/// Kills the server side of every SSH connection of `tester` (the listener survives): the client sees the connection
/// drop while the server stays reachable.
bool dropConnections(const DockerSshd& c) {
    // The bracket keeps pkill from matching its own `sh -c` command line.
    return c.exec("pkill -f 'sshd: teste[r]'; true", true).ok();
}

quint16 freePort() {
    auto l = st::ssh::net::listenTcp("127.0.0.1", 0, 1);
    auto* s = std::get_if<st::ssh::net::UniqueSocket>(&l);
    return s ? st::ssh::net::localPort(s->get()) : 0;
}

/// Answers every modal passphrase/password dialog with `answer` and counts them.
class DialogAnswerer : public QObject {
public:
    explicit DialogAnswerer(QString answer) : m_answer(std::move(answer)) {
        m_timer.setInterval(50);
        connect(&m_timer, &QTimer::timeout, this, [this] {
            if (auto* d = qobject_cast<QInputDialog*>(QApplication::activeModalWidget())) {
                ++count;
                d->setTextValue(m_answer);
                d->accept();
            }
        });
        m_timer.start();
    }
    int count = 0;

private:
    QString m_answer;
    QTimer m_timer;
};

}  // namespace

class TestReconnectDocker : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    std::optional<KeyPair> m_key;
    std::shared_ptr<st::security::InMemoryCredentialStore> m_store;
    std::unique_ptr<SessionManager> m_manager;
    DockerSshd m_srv;  // restartable, keeps its host keys
    int m_counter = 0;

    SavedSession saved(const std::string& name, ReconnectMode mode, int attempts = 20, quint16 port = 0) {
        SavedSession s;
        s.name = name + "-" + std::to_string(++m_counter);
        s.protocol = Protocol::Ssh;
        s.ssh.host = "127.0.0.1";
        s.ssh.port = port != 0 ? port : m_srv.port();
        s.ssh.username = DockerSshd::userName().toStdString();
        s.ssh.auth = st::sessions::SshAuthMethod::PublicKey;
        s.ssh.privateKeyPath = m_key->privatePath.toStdString();
        s.ssh.hostKeyPolicy = st::sessions::KnownHostPolicy::AcceptNew;
        s.ssh.connectTimeoutSeconds = 5;
        s.ssh.reconnectMode = mode;
        s.ssh.reconnectMaxAttempts = attempts;
        auto created = m_manager->createSession(s);
        if (!created.ok()) qWarning() << created.error().message.c_str();
        return created.value();
    }

    struct Workspace {
        QTemporaryDir data;
        WorkspaceController c;
        WorkspaceView v{c};
        Workspace(SessionManager* m) {
            c.setSessionManager(m);
            c.setDataDirectory(data.path());
            c.setReconnectTiming(testTiming());
            v.resize(1000, 600);
            v.show();
        }
        ~Workspace() {
            c.shutdown();
            c.destroyAllTerminals();
        }
        ActiveTerminal* term(PaneId p) const { return c.terminal(p); }
        bool running(PaneId p) const { return c.terminal(p) && c.terminal(p)->status() == PaneStatus::Running; }
        const st::term::Terminal& screen(PaneId p) const { return c.terminal(p)->session()->terminal(); }
        void type(PaneId p, const QString& text) const { c.terminal(p)->session()->sendText(text); }
        ReconnectScheduler* sched(PaneId p) const { return c.reconnectScheduler(p); }
    };

    static bool echoes(Workspace& w, PaneId p, const QString& tag, int timeoutMs = 20000) {
        w.type(p, QString("echo %1_$((40+2))\r").arg(tag));
        const std::string expected = tag.toStdString() + "_42";
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < timeoutMs) {
            if (everShown(w.screen(p), expected)) return true;
            QTest::qWait(50);
        }
        return false;
    }

private slots:
    void initTestCase() {
        QString why;
        if (!DockerSshd::available(&why)) {
            QSKIP(qPrintable("Docker reconnect tests need Docker: " + why));
        }
        QVERIFY(m_dir.isValid());
        m_key = generateKey(m_dir.path(), "reconnect_ed25519", "ed25519");
        QVERIFY2(m_key, "ssh-keygen is required");
        m_store = std::make_shared<st::security::InMemoryCredentialStore>();
        auto opened = SessionManager::open(std::filesystem::path(m_dir.path().toStdWString()) / L"sessions.db", m_store);
        QVERIFY(opened.ok());
        m_manager = std::move(opened).value();
        QVERIFY2(m_srv.startRestartable(*m_key), "the restartable OpenSSH container did not start");
        qInfo() << "container" << m_srv.name() << "on 127.0.0.1:" << m_srv.port();
    }
    void cleanupTestCase() {
        m_srv.stop();
        m_manager.reset();
    }
    void init() {
        // Every case starts with a running server (a failed case may have left it stopped or paused).
        (void)m_srv.unpause();
        if (!tcpPortAccepts(m_srv.port(), 1000)) QVERIFY(m_srv.dockerStart());
        QVERIFY(m_srv.replaceAuthorizedKey(*m_key));
    }

    // ------------------------------------------------------------------------------------------- terminal
    void stopAndStartReconnectsInTheSamePane() {
        const auto s = saved("stopstart", ReconnectMode::Automatic);
        Workspace w(m_manager.get());
        const PaneId p = *w.c.openSaved(QString::fromStdString(s.id));
        QTRY_VERIFY_WITH_TIMEOUT(w.running(p), 30000);
        QVERIFY(echoes(w, p, "BEFORE"));
        const ActiveTerminal* original = w.term(p);
        QElapsedTimer t;
        t.start();
        QVERIFY(m_srv.dockerStop());
        QTRY_VERIFY_WITH_TIMEOUT(w.sched(p) != nullptr && w.sched(p)->phase() != Phase::Idle, 30000);
        const qint64 detectedMs = t.elapsed();
        // The countdown is visible in the pane.
        auto* bar = w.v.frameFor(p)->reconnectBar();
        QTRY_VERIFY_WITH_TIMEOUT(bar->isVisible() && bar->text().contains("Reconnecting in"), 10000);
        qInfo() << "bar:" << bar->text();
        // While the server is down, attempts fail (refused) and are rescheduled with growing delays.
        QTRY_VERIFY_WITH_TIMEOUT(w.sched(p)->attempt() >= 3, 30000);
        QVERIFY(w.sched(p)->phase() == Phase::Waiting || w.sched(p)->phase() == Phase::Connecting);
        QVERIFY(m_srv.dockerStart());
        int attemptsUsed = 0;
        QElapsedTimer back;
        back.start();
        while (!w.running(p) && back.elapsed() < 60000) {
            attemptsUsed = std::max(attemptsUsed, w.sched(p)->attempt());
            QTest::qWait(10);
        }
        QVERIFY(w.running(p));
        QTRY_COMPARE_WITH_TIMEOUT(w.sched(p)->phase(), Phase::Idle, 5000);
        QCOMPARE(w.sched(p)->attempt(), 0);
        QVERIFY(!bar->isVisible());
        QCOMPARE(w.term(p), original);  // same terminal: the screen and history survive
        QVERIFY(everShown(w.screen(p), "BEFORE_42"));
        QVERIFY(echoes(w, p, "AFTER"));
        qInfo() << "loss detected after" << detectedMs << "ms; back after" << t.elapsed() << "ms using" << attemptsUsed << "attempts";
    }

    void droppedConnectionReconnectsAndExitDoesNot() {
        const auto s = saved("drop", ReconnectMode::Automatic);
        Workspace w(m_manager.get());
        const PaneId p = *w.c.openSaved(QString::fromStdString(s.id));
        QTRY_VERIFY_WITH_TIMEOUT(w.running(p), 30000);
        const int before = acceptedLogins(m_srv);
        QVERIFY(dropConnections(m_srv));
        QTRY_VERIFY_WITH_TIMEOUT(w.sched(p) != nullptr, 20000);
        QTRY_VERIFY_WITH_TIMEOUT(w.running(p) && w.sched(p)->phase() == Phase::Idle, 30000);
        QVERIFY(acceptedLogins(m_srv) > before);
        QVERIFY(echoes(w, p, "REDO"));
        // `exit` is a normal end: no reconnect, no bar.
        w.type(p, "exit\r");
        QTRY_COMPARE_WITH_TIMEOUT(w.term(p)->status(), PaneStatus::Disconnected, 20000);
        const int logins = acceptedLogins(m_srv);
        QTest::qWait(3000);
        QCOMPARE(w.sched(p)->phase(), Phase::Idle);
        QCOMPARE(acceptedLogins(m_srv), logins);
    }

    void briefPauseIsNotAReconnectButAPausedServerTimesAnAttemptOut() {
        const auto s = saved("pause", ReconnectMode::Automatic);
        Workspace w(m_manager.get());
        const PaneId p = *w.c.openSaved(QString::fromStdString(s.id));
        QTRY_VERIFY_WITH_TIMEOUT(w.running(p), 30000);
        // (a) A short pause only delays output: the connection survives and nothing reconnects.
        QVERIFY(m_srv.pause());
        w.type(p, "echo PAUSED_$((1+1))\r");
        QTest::qWait(4000);
        QVERIFY(!everShown(w.screen(p), "PAUSED_2"));
        QVERIFY(m_srv.unpause());
        QTRY_VERIFY_WITH_TIMEOUT(everShown(w.screen(p), "PAUSED_2"), 20000);
        QVERIFY(w.running(p));
        QVERIFY(w.sched(p) == nullptr);
        // (b) Server restarted but frozen: TCP is accepted by the kernel, the banner never comes, the attempt times out
        // in the handshake (retryable), and the next attempt after unpausing succeeds.
        QVERIFY(m_srv.dockerStop());
        QTRY_VERIFY_WITH_TIMEOUT(w.sched(p) != nullptr, 30000);
        QVERIFY(m_srv.dockerStart());
        QVERIFY(m_srv.pause());
        const int attemptsAtPause = w.sched(p)->attempt();
        QTRY_VERIFY_WITH_TIMEOUT(everShown(w.screen(p), "timed out") || everShown(w.screen(p), "Timeout"), 60000);
        QTRY_VERIFY_WITH_TIMEOUT(w.sched(p)->attempt() > attemptsAtPause, 30000);
        QVERIFY(!w.running(p));
        QVERIFY(m_srv.unpause());
        QTRY_VERIFY_WITH_TIMEOUT(w.running(p), 90000);
        QVERIFY(echoes(w, p, "THAWED"));
    }

    void changedHostKeyStopsReconnecting() {
        DockerSshd fresh;  // regenerates its host keys on every start
        QVERIFY(fresh.startRestartable(*m_key, {false}));
        const auto s = saved("hostkey", ReconnectMode::Automatic, 20, fresh.port());
        Workspace w(m_manager.get());
        const PaneId p = *w.c.openSaved(QString::fromStdString(s.id));
        QTRY_VERIFY_WITH_TIMEOUT(w.running(p), 30000);
        const int logins = acceptedLogins(fresh);
        QVERIFY(fresh.dockerStop());
        QVERIFY(fresh.dockerStart());  // new host keys
        QTRY_COMPARE_WITH_TIMEOUT(w.sched(p) ? w.sched(p)->phase() : Phase::Idle, Phase::Stopped, 60000);
        QVERIFY2(w.sched(p)->statusText().contains("host key changed"), qPrintable(w.sched(p)->statusText()));
        const int attempts = w.sched(p)->attempt();
        QTest::qWait(4000);
        QCOMPARE(w.sched(p)->attempt(), attempts);
        QCOMPARE(w.sched(p)->phase(), Phase::Stopped);
        QVERIFY(w.v.frameFor(p)->reconnectBar()->isVisible());
        QCOMPARE(acceptedLogins(fresh), logins);  // nothing logged in after the key changed
        fresh.stop();
    }

    void authenticationFailureStopsReconnecting() {
        const auto s = saved("auth", ReconnectMode::Automatic);
        Workspace w(m_manager.get());
        const PaneId p = *w.c.openSaved(QString::fromStdString(s.id));
        QTRY_VERIFY_WITH_TIMEOUT(w.running(p), 30000);
        auto other = generateKey(m_dir.path(), "other_" + QString::number(m_counter), "ed25519");
        QVERIFY(other);
        QVERIFY(m_srv.replaceAuthorizedKey(*other));  // the open session is unaffected; the next login is refused
        QVERIFY(dropConnections(m_srv));
        QTRY_COMPARE_WITH_TIMEOUT(w.sched(p) ? w.sched(p)->phase() : Phase::Idle, Phase::Stopped, 60000);
        QVERIFY2(w.sched(p)->statusText().contains("authentication failed"), qPrintable(w.sched(p)->statusText()));
        QCOMPARE(w.sched(p)->attempt(), 1);  // exactly one attempt, then nothing
        QTest::qWait(3000);
        QCOMPARE(w.sched(p)->attempt(), 1);
        QVERIFY(m_srv.replaceAuthorizedKey(*m_key));
    }

    void cancelStopsFurtherAttempts() {
        const auto s = saved("cancel", ReconnectMode::Automatic);
        Workspace w(m_manager.get());
        const PaneId p = *w.c.openSaved(QString::fromStdString(s.id));
        QTRY_VERIFY_WITH_TIMEOUT(w.running(p), 30000);
        const int logins = acceptedLogins(m_srv);
        QVERIFY(m_srv.dockerStop());
        QTRY_VERIFY_WITH_TIMEOUT(w.sched(p) != nullptr && w.sched(p)->phase() == Phase::Waiting, 30000);
        w.v.frameFor(p)->reconnectBar()->cancelButton()->click();
        QCOMPARE(w.sched(p)->phase(), Phase::Stopped);
        const int attempts = w.sched(p)->attempt();
        QVERIFY(m_srv.dockerStart());
        QTest::qWait(5000);
        QCOMPARE(w.sched(p)->attempt(), attempts);
        QVERIFY(!w.running(p));
        QCOMPARE(acceptedLogins(m_srv), logins);  // nobody logged in after the cancel
        // The user can still reconnect from the bar.
        w.v.frameFor(p)->reconnectBar()->reconnectButton()->click();
        QTRY_VERIFY_WITH_TIMEOUT(w.running(p), 30000);
    }

    void askModeOffersAndWaits() {
        const auto s = saved("ask", ReconnectMode::Ask);
        Workspace w(m_manager.get());
        const PaneId p = *w.c.openSaved(QString::fromStdString(s.id));
        QTRY_VERIFY_WITH_TIMEOUT(w.running(p), 30000);
        QVERIFY(dropConnections(m_srv));
        QTRY_VERIFY_WITH_TIMEOUT(w.sched(p) != nullptr && w.sched(p)->phase() == Phase::Asking, 20000);
        auto* bar = w.v.frameFor(p)->reconnectBar();
        QVERIFY(bar->isVisible() && bar->text().contains("Reconnect?"));
        QTest::qWait(3000);
        QVERIFY(!w.running(p));
        bar->reconnectButton()->click();
        QTRY_VERIFY_WITH_TIMEOUT(w.running(p), 30000);
        QVERIFY(!bar->isVisible());
    }

    void storedPassphraseIsReusedTypedOneIsAskedAgain() {
        auto locked = generateKey(m_dir.path(), "locked_" + QString::number(m_counter), "ed25519", "pass-ZX81-phrase");
        QVERIFY(locked);
        QVERIFY(m_srv.exec(QString("printf '%s\\n' '%1 %2 locked' >> /home/tester/.ssh/authorized_keys").arg(locked->type, locked->base64)).ok());
        auto typed = saved("typed", ReconnectMode::Automatic);
        typed.ssh.privateKeyPath = locked->privatePath.toStdString();
        QVERIFY(m_manager->updateSession(typed).ok());
        auto stored = saved("stored", ReconnectMode::Automatic);
        stored.ssh.privateKeyPath = locked->privatePath.toStdString();
        QVERIFY(m_manager->updateSession(stored).ok());
        QVERIFY(m_manager->setSecret(stored.id, st::security::SecureString("pass-ZX81-phrase")).ok());

        DialogAnswerer answerer("pass-ZX81-phrase");
        Workspace w(m_manager.get());
        const PaneId pt = *w.c.openSaved(QString::fromStdString(typed.id));
        const PaneId ps = *w.c.openSaved(QString::fromStdString(stored.id));
        QTRY_VERIFY_WITH_TIMEOUT(w.running(pt) && w.running(ps), 60000);
        QCOMPARE(answerer.count, 1);  // only the session without a stored secret asked
        QVERIFY(dropConnections(m_srv));
        QTRY_VERIFY_WITH_TIMEOUT(w.sched(pt) != nullptr && w.sched(ps) != nullptr, 20000);
        QTRY_VERIFY_WITH_TIMEOUT(w.running(pt) && w.running(ps), 60000);
        QCOMPARE(answerer.count, 2);  // the typed passphrase was asked for again; the stored one was reused silently
    }

    void tenPaneReconnectStormGoesThroughTheConnectQueue() {
        const auto s = saved("storm", ReconnectMode::Automatic, 30);
        Workspace w(m_manager.get());
        w.c.setReconnectSeed(std::nullopt);
        const int limit = w.c.launchPolicy().maxConcurrentConnects;
        std::vector<PaneId> panes;
        for (int i = 0; i < 10; ++i) panes.push_back(*w.c.openSaved(QString::fromStdString(s.id)));
        auto allRunning = [&] {
            return std::all_of(panes.begin(), panes.end(), [&](PaneId p) { return w.running(p); });
        };
        QTRY_VERIFY_WITH_TIMEOUT(allRunning(), 90000);
        QVERIFY(m_srv.dockerStop());
        QTRY_VERIFY_WITH_TIMEOUT(std::all_of(panes.begin(), panes.end(), [&](PaneId p) { return w.sched(p) != nullptr; }), 30000);
        QVERIFY(m_srv.dockerStart());
        int maxConnecting = 0, maxQueued = 0;
        QElapsedTimer t;
        t.start();
        while (!allRunning() && t.elapsed() < 120000) {
            int connecting = 0, queued = 0;
            for (PaneId p : panes) {
                const auto st = w.term(p)->status();
                connecting += (st == PaneStatus::Connecting || st == PaneStatus::Authenticating || st == PaneStatus::HostKeyVerification) ? 1 : 0;
                queued += st == PaneStatus::Queued ? 1 : 0;
            }
            maxConnecting = std::max(maxConnecting, connecting);
            maxQueued = std::max(maxQueued, queued);
            QTest::qWait(5);
        }
        qInfo() << "storm: all 10 back after" << t.elapsed() << "ms; max connecting" << maxConnecting << "(limit" << limit
                << "), max queued" << maxQueued;
        QVERIFY(allRunning());
        QVERIFY2(maxConnecting <= limit, qPrintable(QString::number(maxConnecting)));
        for (int i = 0; i < 10; ++i) QVERIFY(echoes(w, panes[static_cast<std::size_t>(i)], QString("PANE%1").arg(i)));
    }

    // ------------------------------------------------------------------------------------------- SFTP
    void sftpBrowserReconnectsIntoTheSameDirectory() {
        const auto s = saved("sftp", ReconnectMode::Automatic);
        QTemporaryDir data;
        st::ui::SftpController c;
        c.setSessionManager(m_manager.get());
        c.setReconnectTiming(testTiming());
        const auto id = c.openForSaved(QString::fromStdString(s.id));
        QVERIFY(id);
        auto* b = c.browser(*id);
        QTRY_VERIFY_WITH_TIMEOUT(b->isReady(), 30000);
        b->navigateText("/tmp");
        QTRY_COMPARE_WITH_TIMEOUT(QString::fromStdString(b->currentPath().str()), QString("/tmp"), 20000);
        QVERIFY(m_srv.dockerStop());
        QTRY_VERIFY_WITH_TIMEOUT(c.reconnectScheduler(*id) != nullptr, 30000);
        QTRY_VERIFY_WITH_TIMEOUT(!b->reconnectBar()->isHidden(), 10000);
        qInfo() << "sftp bar:" << b->reconnectBar()->text();
        QVERIFY(m_srv.dockerStart());
        QTRY_VERIFY_WITH_TIMEOUT(b->isReady() && c.reconnectScheduler(*id)->phase() == Phase::Idle, 60000);
        QTRY_COMPARE_WITH_TIMEOUT(QString::fromStdString(b->currentPath().str()), QString("/tmp"), 20000);
        QVERIFY(b->reconnectBar()->isHidden());
        c.shutdown();
    }

    // ------------------------------------------------------------------------------------- forwarding
    void forwardingReconnectsAndRestoresItsListeners() {
        auto s = saved("fwd", ReconnectMode::Automatic);
        const quint16 bind = freePort();
        auto rule = localRule("echo", kEchoPort, "127.0.0.1", bind);
        rule.id = st::sessions::newId();
        rule.enabled = true;
        s.ssh.forwards = {rule};
        QVERIFY(m_manager->updateSession(s).ok());
        QVERIFY(startEcho(m_srv));
        st::ui::ForwardingController c;
        c.setSessionManager(m_manager.get());
        c.setReconnectTiming(testTiming());
        const QString sid = QString::fromStdString(s.id);
        QVERIFY(c.openForSaved(sid));
        QTRY_VERIFY_WITH_TIMEOUT(c.connection(sid) && c.connection(sid)->state() == st::forwarding::ServiceState::Ready, 30000);
        QVERIFY(c.connection(sid)->startRule(QString::fromStdString(rule.id)));
        auto roundTrip = [&](int seed) {
            Conn conn;
            if (!conn.open("127.0.0.1", bind)) return false;
            const QByteArray payload = sftptest::pseudoRandom(50000, static_cast<quint64>(seed));
            return conn.sendAll(payload) && conn.recvExactly(static_cast<std::size_t>(payload.size())) == payload;
        };
        QTRY_VERIFY_WITH_TIMEOUT(roundTrip(1), 20000);
        QVERIFY(m_srv.dockerStop());
        QTRY_VERIFY_WITH_TIMEOUT(c.reconnectScheduler(sid) != nullptr, 30000);
        QTRY_VERIFY_WITH_TIMEOUT(!c.view(sid)->reconnectBar()->isHidden(), 10000);
        QVERIFY(m_srv.dockerStart());
        QVERIFY(startEcho(m_srv));
        QTRY_VERIFY_WITH_TIMEOUT(c.connection(sid) && c.connection(sid)->state() == st::forwarding::ServiceState::Ready, 60000);
        QTRY_VERIFY_WITH_TIMEOUT(roundTrip(2), 30000);  // the listener that was running came back on the same port
        QCOMPARE(c.reconnectScheduler(sid)->phase(), Phase::Idle);
        c.shutdown();
    }
};

QTEST_MAIN(TestReconnectDocker)
#include "test_reconnect_docker.moc"
