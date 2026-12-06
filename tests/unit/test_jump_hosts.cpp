// Jump hosts (ProxyJump): chains of real SSH connections, each hop host-key verified and authenticated on its own.
#include <QtTest>

#include "common/Logger.h"
#include "fwd_fixture.h"
#include "ssh_fixture.h"

using namespace fwdtest;
using st::ssh::SshErrorKind;

namespace {
constexpr const char* kPwJ1 = "pw-jump-one-AAA111";
constexpr const char* kPwJ2 = "pw-jump-two-BBB222";
constexpr const char* kPwT = "pw-target-CCC333";

/// Answers per hop: different secrets for jump 1, jump 2 and the target; records who was asked what.
class HopScripted : public sftptest::ScriptedInteraction {
public:
    std::vector<std::string> hopPasswords;
    std::mutex m;
    std::vector<int> hopPrompted;  // hop indices that were asked for a password
    std::vector<quint16> hostKeyPorts;
    std::atomic<int> targetPrompts{0};

    st::ssh::HostKeyDecision confirmHostKey(const st::ssh::HostKeyPrompt& p, std::stop_token s) override {
        {
            std::lock_guard lock(m);
            hostKeyPorts.push_back(p.port);
        }
        return ScriptedInteraction::confirmHostKey(p, s);
    }
    std::optional<st::security::SecureString> hopPassword(const st::ssh::JumpHop&, std::size_t index, st::ssh::PasswordReason,
                                                          std::stop_token) override {
        std::lock_guard lock(m);
        hopPrompted.push_back(static_cast<int>(index));
        if (index >= hopPasswords.size()) return std::nullopt;
        return st::security::SecureString(hopPasswords[index]);
    }
    std::optional<st::security::SecureString> password(const std::string&, const std::string&, st::ssh::PasswordReason,
                                                       std::stop_token) override {
        ++targetPrompts;
        return st::security::SecureString(passwordValue);
    }
    bool hopWasAsked(int i) {
        std::lock_guard lock(m);
        return std::find(hopPrompted.begin(), hopPrompted.end(), i) != hopPrompted.end();
    }
    std::size_t hostKeyPromptCount() {
        std::lock_guard lock(m);
        return hostKeyPorts.size();
    }
    bool prompted(quint16 port) {
        std::lock_guard lock(m);
        return std::find(hostKeyPorts.begin(), hostKeyPorts.end(), port) != hostKeyPorts.end();
    }
};

std::shared_ptr<HopScripted> script(std::vector<std::string> hops = {kPwJ1, kPwJ2}, const char* target = kPwT) {
    auto i = std::make_shared<HopScripted>();
    i->hopPasswords = std::move(hops);
    i->passwordValue = target;
    i->hostKey = st::ssh::HostKeyDecision::AcceptAndSave;
    return i;
}

st::ssh::JumpHop hop(quint16 port, const char* user) {
    st::ssh::JumpHop h;
    h.host = "127.0.0.1";
    h.port = port;
    h.username = user;
    h.authMethods = {{st::ssh::AuthMethodKind::Password, {}}};
    return h;
}

quint16 freeLocalPort() {
    auto tmp = net::listenTcp("127.0.0.1", 0, 1);
    const quint16 p = net::localPort(std::get<net::UniqueSocket>(tmp).get());
    std::get<net::UniqueSocket>(tmp).reset();
    return p;
}
}  // namespace

class JumpHostTest : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    sshtest::PyServer m_j1, m_j2, m_target;
    EchoServer m_echo;
    QString m_root;
    QString m_logPath;

    st::ssh::SshSessionConfig chain(int hops) {
        auto c = sftptest::passwordConfig(m_target.port(), "tester");
        if (hops >= 1) c.jumpChain.push_back(hop(m_j1.port(), "j1"));
        if (hops >= 2) c.jumpChain.push_back(hop(m_j2.port(), "j2"));
        return c;
    }
    std::unique_ptr<FwdRig> connect(int hops, std::shared_ptr<HopScripted> in = script()) {
        auto rig = std::make_unique<FwdRig>(chain(hops), std::make_shared<st::security::InMemoryHostKeyStore>(), in);
        return rig->waitReady(60000) ? std::move(rig) : nullptr;
    }
    bool learn(quint16 port, const char* user, const char* pw, std::shared_ptr<st::security::HostKeyStore> into) {
        auto in = std::make_shared<sftptest::ScriptedInteraction>();
        in->passwordValue = pw;
        in->hostKey = st::ssh::HostKeyDecision::AcceptAndSave;
        FwdRig rig(sftptest::passwordConfig(port, user), std::move(into), in);
        return rig.waitReady();
    }

private slots:
    void initTestCase() {
        QVERIFY(m_dir.isValid());
        if (qEnvironmentVariableIsSet("ST_TEST_KEEP_DIR")) m_dir.setAutoRemove(false);
        m_root = m_dir.filePath("root");
        QDir().mkpath(m_root + "/docs");
        QVERIFY(sftptest::writeFile(m_root + "/docs/a.txt", "hello through the chain"));
        QDir().mkpath(m_dir.filePath("log"));
        m_logPath = m_dir.filePath("log/securet.log");
        st::log::LoggerOptions lo;
        lo.file = m_logPath.toStdString();
        lo.level = st::log::Level::Trace;
        st::log::logger().start(lo);
        QVERIFY(m_echo.start());
        QVERIFY(m_j1.start({"--host-key", m_dir.filePath("hk-j1"), "--user", "j1", "--password", kPwJ1, "--forwarding"}));
        QVERIFY(m_j2.start({"--host-key", m_dir.filePath("hk-j2"), "--user", "j2", "--password", kPwJ2, "--forwarding"}));
        QVERIFY(m_target.start({"--host-key", m_dir.filePath("hk-t"), "--user", "tester", "--password", kPwT, "--forwarding", "--sftp-root", m_root}));
    }
    void cleanupTestCase() {
        m_j1.stop();
        m_j2.stop();
        m_target.stop();
        m_echo.stop();
        st::log::logger().stop();
        QFile log(m_logPath);
        QVERIFY(log.open(QIODevice::ReadOnly));
        const QByteArray text = log.readAll();
        QVERIFY2(text.size() > 2000, "the log should contain the jump lifecycle");
        for (const char* secret : {kPwJ1, kPwJ2, kPwT}) {
            QVERIFY2(!text.contains(secret), "no hop password may appear in the log");
        }
    }

    // ------------------------------------------------------------------------------------------ topology
    void zeroHopsStillWorks() {
        auto rig = connect(0);
        QVERIFY(rig);
        const auto id = rig->add(localRule("direct", m_echo.port()));
        QVERIFY(!id.empty());
        Conn c;
        QVERIFY(c.open("127.0.0.1", rig->service->status(id)->boundPort));
        QVERIFY(c.sendAll("direct"));
        QCOMPARE(c.recvExactly(6), QByteArray("direct"));
    }
    void oneJumpHostCarriesLocalAndDynamicForwards() {
        auto in = script();
        auto rig = connect(1, in);
        QVERIFY(rig);
        QVERIFY(rig->sawNotice("jump host 1/1"));
        const auto l = rig->add(localRule("via-1", m_echo.port()));
        const auto d = rig->add(dynamicRule("socks-via-1"));
        QVERIFY(!l.empty() && !d.empty());
        Conn c;
        QVERIFY(c.open("127.0.0.1", rig->service->status(l)->boundPort));
        QVERIFY(c.sendAll("one hop"));
        QCOMPARE(c.recvExactly(7), QByteArray("one hop"));
        Conn s;
        QCOMPARE(socksConnect(s, rig->service->status(d)->boundPort, ipv4Bytes(127, 0, 0, 1), 1, m_echo.port()), 0);
        QVERIFY(s.sendAll("socks one hop"));
        QCOMPARE(s.recvExactly(13), QByteArray("socks one hop"));
        QVERIFY(in->hopWasAsked(0));
        QVERIFY(!in->hopWasAsked(1));
        QCOMPARE(in->targetPrompts.load(), 1);
    }
    void twoJumpHostsWithDifferentCredentialsCarryForwards() {
        auto in = script();
        auto store = std::make_shared<st::security::InMemoryHostKeyStore>();
        auto rig = std::make_unique<FwdRig>(chain(2), store, in);
        QVERIFY(rig->waitReady(60000));
        QVERIFY(rig->sawNotice("jump host 2/2"));
        const auto l = rig->add(localRule("via-2", m_echo.port()));
        const auto d = rig->add(dynamicRule("socks-via-2"));
        const auto r = rig->add(remoteRule("rev-via-2", m_echo.port()));
        QVERIFY(!l.empty() && !d.empty() && !r.empty());
        Conn c;
        QVERIFY(c.open("127.0.0.1", rig->service->status(l)->boundPort));
        const QByteArray payload = sftptest::pseudoRandom(400000, 9);
        QVERIFY(c.sendAll(payload));
        QCOMPARE(c.recvExactly(static_cast<std::size_t>(payload.size())), payload);
        Conn s;
        QCOMPARE(socksConnect(s, rig->service->status(d)->boundPort, "localhost", 3, m_echo.port()), 0);
        QVERIFY(s.sendAll("socks two hops"));
        QCOMPARE(s.recvExactly(14), QByteArray("socks two hops"));
        Conn rc;  // remote forward on the target, reached through the chain
        QVERIFY(rc.open("127.0.0.1", rig->service->status(r)->boundPort));
        QVERIFY(rc.sendAll("reverse"));
        QCOMPARE(rc.recvExactly(7), QByteArray("reverse"));
        QVERIFY(in->hopWasAsked(0) && in->hopWasAsked(1));
        // every hop and the target went through host-key verification (trust-on-first-use stored each key)
        for (quint16 port : {m_j1.port(), m_j2.port(), m_target.port()}) {
            QVERIFY(!store->trustedKeyTypes("127.0.0.1", port).empty());
        }
    }
    void largeTransferThroughTwoHopsMatchesTheChecksum() {
        auto rig = connect(2);
        QVERIFY(rig);
        const auto l = rig->add(localRule("big-2", m_echo.port()));
        Conn c;
        QVERIFY(c.open("127.0.0.1", rig->service->status(l)->boundPort));
        const auto r = echoRoundTrip(c, qint64(10) << 20, 180000);
        QVERIFY2(r.ok, qPrintable(QString("received %1").arg(r.received)));
        qInfo().noquote() << QStringLiteral("10 MB through two jump hosts: %1 s, working set +%2 MiB")
                                 .arg(r.seconds, 0, 'f', 2).arg(r.workingSetGrowthMiB, 0, 'f', 1);
    }
    void terminalAndSftpRunThroughTheChainWhileForwardingIsActive() {
        auto fwd = connect(2);
        QVERIFY(fwd);
        const auto l = fwd->add(localRule("coexist", m_echo.port()));
        QVERIFY(!l.empty());
        // terminal over the same chain (its own connection), answering hop prompts through per-hop presets
        sshtest::SshRig terminal(chain(2), std::make_shared<st::security::InMemoryHostKeyStore>());
        terminal.answers.hostKey = st::ssh::HostKeyDecision::AcceptAndSave;
        terminal.transport.setHopCredentials(0, st::security::SecureString(kPwJ1), st::security::SecureString());
        terminal.transport.setHopCredentials(1, st::security::SecureString(kPwJ2), st::security::SecureString());
        terminal.transport.setCredentials(st::security::SecureString(kPwT), st::security::SecureString());
        terminal.transport.open();
        QTRY_VERIFY_WITH_TIMEOUT(terminal.running(), 60000);
        terminal.type("hello chain\r");
        QTRY_VERIFY_WITH_TIMEOUT(sshtest::screenContains(terminal.term(), "GOT:hello chain"), 20000);
        QCOMPARE(terminal.answers.passwordPrompts, 0);  // presets covered every hop and the target
        // SFTP over the chain
        sftptest::Rig files(chain(2), std::make_shared<st::security::InMemoryHostKeyStore>(), script());
        QVERIFY(files.ready(60000));
        const auto listing = files.list(st::sftp::SftpPath::parse("/docs").value());
        QVERIFY(listing);
        QCOMPARE(listing->entries.size(), std::size_t(1));
        // forwarding still alive and the terminal still typing
        Conn c;
        QVERIFY(c.open("127.0.0.1", fwd->service->status(l)->boundPort));
        QVERIFY(c.sendAll("still here"));
        QCOMPARE(c.recvExactly(10), QByteArray("still here"));
        terminal.type("after\r");
        QTRY_VERIFY_WITH_TIMEOUT(sshtest::screenContains(terminal.term(), "GOT:after"), 20000);
    }

    // ------------------------------------------------------------------------------------------ failures name the hop
    void wrongPasswordAtHopTwoNamesTheHopAndNeverReportsTheTargetConnected() {
        auto in = script({kPwJ1, "wrong"});
        FwdRig rig(chain(2), std::make_shared<st::security::InMemoryHostKeyStore>(), in);
        QVERIFY(rig.waitFor([&] { return rig.finished(); }, 60000));
        QCOMPARE(rig.error().kind, SshErrorKind::AuthenticationFailed);
        const QString message = QString::fromStdString(rig.error().message);
        QVERIFY2(message.contains("Jump host 2/2") && message.contains("127.0.0.1"), qPrintable(message));
        QVERIFY(std::find(rig.states.begin(), rig.states.end(), st::forwarding::ServiceState::Ready) == rig.states.end());
        QCOMPARE(in->targetPrompts.load(), 0);  // the target was never contacted
        QVERIFY(!message.contains("wrong"));
    }
    void wrongPasswordAtHopOneStopsBeforeHopTwo() {
        auto in = script({"wrong", kPwJ2});
        FwdRig rig(chain(2), std::make_shared<st::security::InMemoryHostKeyStore>(), in);
        QVERIFY(rig.waitFor([&] { return rig.finished(); }, 60000));
        QVERIFY(QString::fromStdString(rig.error().message).contains("Jump host 1/2"));
        QVERIFY(!in->hopWasAsked(1));
    }
    void wrongTargetPasswordIsReportedAsTheTarget() {
        auto in = script({kPwJ1, kPwJ2}, "wrong");
        FwdRig rig(chain(2), std::make_shared<st::security::InMemoryHostKeyStore>(), in);
        QVERIFY(rig.waitFor([&] { return rig.finished(); }, 60000));
        QCOMPARE(rig.error().kind, SshErrorKind::AuthenticationFailed);
        const QString message = QString::fromStdString(rig.error().message);
        QVERIFY2(message.startsWith("Target 127.0.0.1"), qPrintable(message));
        QVERIFY(!message.contains("Jump host"));
    }
    void unreachableTargetIsReportedThroughTheLastHop() {
        auto cfg = chain(2);
        cfg.port = freeLocalPort();
        FwdRig rig(cfg, std::make_shared<st::security::InMemoryHostKeyStore>(), script());
        QVERIFY(rig.waitFor([&] { return rig.finished(); }, 60000));
        const QString message = QString::fromStdString(rig.error().message);
        QVERIFY2(message.contains("Jump host 2/2") && message.contains("cannot reach"), qPrintable(message));
    }

    // ------------------------------------------------------------------------------------------ host-key verification per hop
    void everyHopMustBeTrustedUnderStrictPolicy() {
        auto strictChain = [&] {
            auto c = chain(2);
            c.hostKeyPolicy = st::ssh::HostKeyPolicy::Strict;
            return c;
        };
        {  // unknown hop 1 (hop 2 and target known)
            auto store = std::make_shared<st::security::InMemoryHostKeyStore>();
            QVERIFY(learn(m_j2.port(), "j2", kPwJ2, store));
            QVERIFY(learn(m_target.port(), "tester", kPwT, store));
            auto in = script();
            FwdRig rig(strictChain(), store, in);
            QVERIFY(rig.waitFor([&] { return rig.finished(); }, 60000));
            QCOMPARE(rig.error().kind, SshErrorKind::HostKeyRejected);
            QVERIFY(QString::fromStdString(rig.error().message).contains("Jump host 1/2"));
            QVERIFY(!in->hopWasAsked(0));  // no credential reached the untrusted jump host
        }
        {  // unknown hop 2 (hop 1 and target known)
            auto store = std::make_shared<st::security::InMemoryHostKeyStore>();
            QVERIFY(learn(m_j1.port(), "j1", kPwJ1, store));
            QVERIFY(learn(m_target.port(), "tester", kPwT, store));
            auto in = script();
            FwdRig rig(strictChain(), store, in);
            QVERIFY(rig.waitFor([&] { return rig.finished(); }, 60000));
            QCOMPARE(rig.error().kind, SshErrorKind::HostKeyRejected);
            QVERIFY(QString::fromStdString(rig.error().message).contains("Jump host 2/2"));
            QVERIFY(in->hopWasAsked(0));
            QVERIFY(!in->hopWasAsked(1));
        }
        {  // unknown target (both hops known)
            auto store = std::make_shared<st::security::InMemoryHostKeyStore>();
            QVERIFY(learn(m_j1.port(), "j1", kPwJ1, store));
            QVERIFY(learn(m_j2.port(), "j2", kPwJ2, store));
            auto in = script();
            FwdRig rig(strictChain(), store, in);
            QVERIFY(rig.waitFor([&] { return rig.finished(); }, 60000));
            QCOMPARE(rig.error().kind, SshErrorKind::HostKeyRejected);
            QVERIFY(QString::fromStdString(rig.error().message).startsWith("Target"));
            QCOMPARE(in->targetPrompts.load(), 0);
        }
        {  // everything trusted: Strict is satisfied and nothing is asked
            auto store = std::make_shared<st::security::InMemoryHostKeyStore>();
            QVERIFY(learn(m_j1.port(), "j1", kPwJ1, store));
            QVERIFY(learn(m_j2.port(), "j2", kPwJ2, store));
            QVERIFY(learn(m_target.port(), "tester", kPwT, store));
            auto in = script();
            FwdRig rig(strictChain(), store, in);
            QVERIFY(rig.waitReady(60000));
            QCOMPARE(in->hostKeyPromptCount(), std::size_t(0));
        }
    }
    void aChangedHostKeyAtAnyHopIsRejectedBeforeCredentialsAreSent() {
        const std::string other = "AAAAC3NzaC1lZDI1NTE5AAAAIPlaceholderKeyThatDoesNotMatchTheRealServerKey0000";
        for (int which = 0; which < 3; ++which) {  // 0 = jump 1, 1 = jump 2, 2 = target
            auto store = std::make_shared<st::security::InMemoryHostKeyStore>();
            const quint16 ports[3] = {m_j1.port(), m_j2.port(), m_target.port()};
            const char* users[3] = {"j1", "j2", "tester"};
            const char* pws[3] = {kPwJ1, kPwJ2, kPwT};
            for (int i = 0; i < 3; ++i) {
                if (i == which) {
                    QVERIFY(store->add({"127.0.0.1", ports[i], "ssh-ed25519", other}));
                } else {
                    QVERIFY(learn(ports[i], users[i], pws[i], store));
                }
            }
            auto in = script();
            in->hostKey = st::ssh::HostKeyDecision::Reject;
            FwdRig rig(chain(2), store, in);  // AcceptNew: even trust-on-first-use must refuse a CHANGED key
            QVERIFY(rig.waitFor([&] { return rig.finished(); }, 60000));
            QCOMPARE(rig.error().kind, SshErrorKind::HostKeyChanged);
            const QString m = QString::fromStdString(rig.error().message);
            if (which == 0) QVERIFY2(m.contains("Jump host 1/2"), qPrintable(m));
            if (which == 1) QVERIFY2(m.contains("Jump host 2/2"), qPrintable(m));
            if (which == 2) QVERIFY2(m.startsWith("Target"), qPrintable(m));
            QCOMPARE(in->hopWasAsked(0), which > 0);
            QCOMPARE(in->hopWasAsked(1), which > 1);
            QCOMPARE(in->targetPrompts.load(), 0);
        }
    }

    // ------------------------------------------------------------------------------------------ failures and cleanup
    void losingAJumpHostFailsTheForwardsAndFreesEverything() {
        sshtest::PyServer j1;
        QVERIFY(j1.start({"--host-key", m_dir.filePath("hk-j1b"), "--user", "j1", "--password", kPwJ1, "--forwarding"}));
        auto cfg = sftptest::passwordConfig(m_target.port(), "tester");
        cfg.jumpChain.push_back(hop(j1.port(), "j1"));
        FwdRig rig(cfg, std::make_shared<st::security::InMemoryHostKeyStore>(), script());
        QVERIFY(rig.waitReady(60000));
        const auto l = rig.add(localRule("loss", m_echo.port()));
        const quint16 lp = rig.service->status(l)->boundPort;
        Conn c;
        QVERIFY(c.open("127.0.0.1", lp));
        QVERIFY(c.sendAll("up"));
        QCOMPARE(c.recvExactly(2), QByteArray("up"));
        j1.stop();
        QVERIFY(rig.waitFor([&] { return rig.finished(); }, 30000));
        QCOMPARE(rig.service->status(l)->state, ForwardState::Failed);
        QVERIFY(c.waitClosed(5000));
        QVERIFY(!sshtest::tcpPortAccepts(lp));
    }
    void shutdownDuringATwoHopTransferIsBoundedAndLeaksNothing() {
        {  // warm up
            auto rig = connect(2);
            QVERIFY(rig);
        }
        QTest::qWait(500);
        const DWORD threads = processThreadCount();
        const DWORD handles = processHandleCount();
        for (int round = 0; round < 4; ++round) {
            auto rig = connect(2);
            QVERIFY(rig);
            const auto l = rig->add(localRule("busy", m_echo.port()));
            std::vector<std::unique_ptr<Conn>> conns;
            for (int i = 0; i < 6; ++i) {
                conns.push_back(std::make_unique<Conn>());
                QVERIFY(conns.back()->open("127.0.0.1", rig->service->status(l)->boundPort));
                QVERIFY(conns.back()->sendAll(sftptest::pseudoRandom(500000, static_cast<quint64>(i + 1))));
            }
            QTRY_VERIFY_WITH_TIMEOUT(rig->service->bytesForwarded() > (1 << 19), 15000);
            const qint64 t0 = nowMs();
            rig->service->requestDisconnect();
            QVERIFY(rig->service->waitForFinished(std::chrono::milliseconds(8000)));
            QVERIFY2(nowMs() - t0 < 8000, "shutdown through a chain is bounded");
        }
        QTest::qWait(1000);
        qInfo() << "threads" << threads << "->" << processThreadCount() << " handles" << handles << "->" << processHandleCount();
        QVERIFY2(processThreadCount() <= threads + 2, "bridge or worker threads leaked");
        QVERIFY2(processHandleCount() <= handles + 40, "sockets leaked");
    }
    void failedHandshakesLeaveNoThreadsOrSocketsBehind() {
        {  // warm up
            auto in = script({kPwJ1, "wrong"});
            FwdRig rig(chain(2), std::make_shared<st::security::InMemoryHostKeyStore>(), in);
            QVERIFY(rig.waitFor([&] { return rig.finished(); }, 60000));
        }
        QTest::qWait(500);
        const DWORD threads = processThreadCount();
        const DWORD handles = processHandleCount();
        for (int i = 0; i < 5; ++i) {
            auto in = script({kPwJ1, "wrong"});
            FwdRig rig(chain(2), std::make_shared<st::security::InMemoryHostKeyStore>(), in);
            QVERIFY(rig.waitFor([&] { return rig.finished(); }, 60000));
        }
        QTest::qWait(1000);
        qInfo() << "threads" << threads << "->" << processThreadCount() << " handles" << handles << "->" << processHandleCount();
        QVERIFY2(processThreadCount() <= threads + 2, "threads leaked after failed multi-hop connects");
        QVERIFY2(processHandleCount() <= handles + 30, "sockets leaked after failed multi-hop connects");
    }
};

QTEST_MAIN(JumpHostTest)
#include "test_jump_hosts.moc"
