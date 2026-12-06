// Forwarding integration tests: a real ForwardingService against the asyncssh test server (no external machine).
#include <QtTest>
#include <atomic>
#include <optional>

#include "common/Logger.h"
#include "fwd_fixture.h"

using namespace fwdtest;
using st::ssh::SshErrorKind;

namespace {
constexpr const char* kPassword = "fwd-secret-PASSWORD-91c2";
constexpr const char* kSentinel = "SENTINEL-PAYLOAD-7f3a-do-not-log";

std::shared_ptr<sftptest::ScriptedInteraction> okInteraction(const char* password = kPassword) {
    auto i = std::make_shared<sftptest::ScriptedInteraction>();
    i->passwordValue = password;
    i->hostKey = st::ssh::HostKeyDecision::AcceptAndSave;
    return i;
}

// Holds the password answer until the test opens the gate, so "the start command is queued before authentication
// fails" is a fact of the test, not a timing assumption.
class GatedInteraction : public sftptest::ScriptedInteraction {
public:
    std::atomic<bool> open{false};
    std::optional<st::security::SecureString> password(const std::string& user, const std::string& host, st::ssh::PasswordReason reason,
                                                       std::stop_token stop) override {
        for (int i = 0; i < 2000 && !open.load() && !stop.stop_requested(); ++i) Sleep(10);
        return ScriptedInteraction::password(user, host, reason, stop);
    }
};

quint16 freePort() {
    auto tmp = net::listenTcp("127.0.0.1", 0, 1);
    const quint16 p = net::localPort(std::get<net::UniqueSocket>(tmp).get());
    std::get<net::UniqueSocket>(tmp).reset();
    return p;
}
}  // namespace

class ForwardingServiceTest : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    sshtest::PyServer m_srv;       // forwarding allowed
    sshtest::PyServer m_noRemote;  // refuses tcpip-forward
    EchoServer m_echo;
    QString m_logPath;

    std::unique_ptr<FwdRig> connect(sshtest::PyServer& server, ForwardLimits limits = {}) {
        auto rig = std::make_unique<FwdRig>(sftptest::passwordConfig(server.port()), std::make_shared<st::security::InMemoryHostKeyStore>(),
                                            okInteraction(), limits);
        return rig->waitReady() ? std::move(rig) : nullptr;
    }

private slots:
    void initTestCase() {
        QVERIFY(m_dir.isValid());
        if (qEnvironmentVariableIsSet("ST_TEST_KEEP_DIR")) m_dir.setAutoRemove(false);
        QDir().mkpath(m_dir.filePath("log"));
        m_logPath = m_dir.filePath("log/securet.log");
        st::log::LoggerOptions lo;
        lo.file = m_logPath.toStdString();
        lo.level = st::log::Level::Trace;
        st::log::logger().start(lo);
        QVERIFY(m_echo.start());
        QVERIFY(m_srv.start({"--host-key", m_dir.filePath("hk1"), "--password", kPassword, "--forwarding"}));
        QVERIFY(m_noRemote.start({"--host-key", m_dir.filePath("hk2"), "--password", kPassword, "--forwarding", "--no-remote-forward"}));
    }
    void cleanupTestCase() {
        m_srv.stop();
        m_noRemote.stop();
        m_echo.stop();
        st::log::logger().stop();
        QFile log(m_logPath);
        QVERIFY(log.open(QIODevice::ReadOnly));
        const QByteArray text = log.readAll();
        QVERIFY2(text.size() > 2000, "the log should contain the forwarding lifecycle");
        QVERIFY2(!text.contains(kPassword), "the password must never be logged");
        QVERIFY2(!text.contains(kSentinel), "forwarded payload must never be logged");
        QVERIFY2(!text.contains("BEGIN OPENSSH PRIVATE KEY"), "no key material in logs");
    }

    // ------------------------------------------------------------------------------------------ connection
    void connectsAndReportsStates() {
        auto rig = connect(m_srv);
        QVERIFY(rig);
        QCOMPARE(rig->service->state(), ServiceState::Ready);
        QVERIFY(std::find(rig->states.begin(), rig->states.end(), ServiceState::Connecting) != rig->states.end());
    }
    void wrongPasswordFailsTheServiceAndQueuedRules() {
        auto gated = std::make_shared<GatedInteraction>();
        gated->passwordValue = "wrong";
        gated->hostKey = st::ssh::HostKeyDecision::AcceptAndSave;
        FwdRig rig(sftptest::passwordConfig(m_srv.port()), std::make_shared<st::security::InMemoryHostKeyStore>(), gated);
        QVERIFY(!rig.service->addRule(localRule("early", m_echo.port())));
        const auto id = rig.service->rules().front().id;
        QVERIFY(rig.service->startRule(id));
        gated->open = true;  // only now may authentication (and therefore the connection) fail
        QVERIFY(rig.waitFor([&] { return rig.finished(); }, 60000));
        QCOMPARE(rig.error().kind, SshErrorKind::AuthenticationFailed);
        const auto st = rig.service->status(id);
        QVERIFY(st);
        QCOMPARE(st->state, ForwardState::Failed);
        QCOMPARE(rig.service->state(), ServiceState::Closed);
    }
    // Regression (Phase 8b): a command that arrives after the worker stopped reading its queue used to be accepted
    // (true) and silently never processed, leaving the rule "Disabled". It must be refused instead.
    void commandsAfterTheServiceFinishedAreRefusedNotDropped() {
        FwdRig rig(sftptest::passwordConfig(m_srv.port()), std::make_shared<st::security::InMemoryHostKeyStore>(), okInteraction("wrong"));
        QVERIFY(rig.waitFor([&] { return rig.finished(); }, 60000));
        QVERIFY(rig.service->addRule(localRule("too-late", m_echo.port())).has_value());
        QVERIFY(!rig.service->startRule("rule-1"));
        QVERIFY(!rig.service->stopRule("rule-1"));
    }
    void strictPolicyRejectsUnknownHostKeysAndSharesTheStore() {
        auto cfg = sftptest::passwordConfig(m_srv.port());
        cfg.hostKeyPolicy = st::ssh::HostKeyPolicy::Strict;
        auto store = std::make_shared<st::security::InMemoryHostKeyStore>();
        auto interaction = okInteraction();
        {
            FwdRig rig(cfg, store, interaction);
            QVERIFY(rig.waitFor([&] { return rig.finished(); }, 30000));
            QCOMPARE(rig.error().kind, SshErrorKind::HostKeyRejected);
        }
        QCOMPARE(interaction->passwordPrompts.load(), 0);  // no credential is sent to an untrusted host
        cfg.hostKeyPolicy = st::ssh::HostKeyPolicy::AcceptNew;
        {
            FwdRig learn(cfg, store, interaction);
            QVERIFY(learn.waitReady());
        }
        QVERIFY(!store->trustedKeyTypes("127.0.0.1", m_srv.port()).empty());
        cfg.hostKeyPolicy = st::ssh::HostKeyPolicy::Strict;
        FwdRig again(cfg, store, interaction);  // now trusted: Strict is satisfied by the same store
        QVERIFY(again.waitReady());
    }
    void changedHostKeyIsRejectedBeforeAnyCredentialIsSent() {
        auto tampered = std::make_shared<st::security::InMemoryHostKeyStore>();
        const std::string other = "AAAAC3NzaC1lZDI1NTE5AAAAIPlaceholderKeyThatDoesNotMatchTheRealServerKey0000";
        QVERIFY(tampered->add({"127.0.0.1", m_srv.port(), "ssh-ed25519", other}));
        auto interaction = okInteraction();
        interaction->hostKey = st::ssh::HostKeyDecision::Reject;
        FwdRig rig(sftptest::passwordConfig(m_srv.port()), tampered, interaction);  // AcceptNew still refuses a CHANGED key
        QVERIFY(rig.waitFor([&] { return rig.finished(); }, 30000));
        QCOMPARE(rig.error().kind, SshErrorKind::HostKeyChanged);
        QCOMPARE(interaction->passwordPrompts.load(), 0);
    }

    // ------------------------------------------------------------------------------------------ local forwarding
    void localForwardRoundTripsExactBytesAndReportsTheBoundPort() {
        auto rig = connect(m_srv);
        QVERIFY(rig);
        const auto id = rig->add(localRule("echo", m_echo.port()));
        QVERIFY(!id.empty());
        const auto st = rig->service->status(id);
        QVERIFY(st->boundPort != 0);
        QCOMPARE(st->boundAddress, std::string("127.0.0.1"));
        QByteArray all(256, 0);
        for (int i = 0; i < 256; ++i) all[i] = static_cast<char>(i);
        for (const QByteArray& payload : {QByteArray("x"), QByteArray("hello forward"), all, sftptest::pseudoRandom(100000)}) {
            Conn c;
            QVERIFY(c.open("127.0.0.1", st->boundPort));
            QVERIFY(c.sendAll(payload));
            QCOMPARE(c.recvExactly(static_cast<std::size_t>(payload.size())), payload);
        }
        QTRY_COMPARE_WITH_TIMEOUT(rig->service->status(id)->totalConnections, std::uint64_t(4), 5000);
        QVERIFY(rig->service->status(id)->bytesToRemote > 100000);
    }
    void twoRulesShareOneSshConnection() {
        auto rig = connect(m_srv);
        QVERIFY(rig);
        const auto a = rig->add(localRule("a", m_echo.port()));
        const auto b = rig->add(localRule("b", m_echo.port()));
        QVERIFY(!a.empty() && !b.empty());
        QVERIFY(rig->service->status(a)->boundPort != rig->service->status(b)->boundPort);
        Conn ca, cb;
        QVERIFY(ca.open("127.0.0.1", rig->service->status(a)->boundPort));
        QVERIFY(cb.open("127.0.0.1", rig->service->status(b)->boundPort));
        QVERIFY(ca.sendAll("AAAA"));
        QVERIFY(cb.sendAll("BBBBBB"));
        QCOMPARE(ca.recvExactly(4), QByteArray("AAAA"));
        QCOMPARE(cb.recvExactly(6), QByteArray("BBBBBB"));
    }
    void bindFailureFailsOnlyThatRule() {
        auto rig = connect(m_srv);
        QVERIFY(rig);
        auto occupied = net::listenTcp("127.0.0.1", 0, 1);
        QVERIFY(std::holds_alternative<net::UniqueSocket>(occupied));
        const quint16 port = net::localPort(std::get<net::UniqueSocket>(occupied).get());
        const auto bad = rig->add(localRule("busy", m_echo.port(), "127.0.0.1", port), ForwardState::Failed);
        QVERIFY(!bad.empty());
        const auto st = rig->service->status(bad);
        QCOMPARE(st->error.kind, SshErrorKind::LocalBindFailed);
        QVERIFY2(QString::fromStdString(st->error.message).contains(QString::number(port)), "the message names the endpoint");
        const auto good = rig->add(localRule("fine", m_echo.port()));
        QVERIFY(!good.empty());
        QCOMPARE(rig->service->state(), ServiceState::Ready);
        Conn c;
        QVERIFY(c.open("127.0.0.1", rig->service->status(good)->boundPort));
        QVERIFY(c.sendAll("ok"));
        QCOMPARE(c.recvExactly(2), QByteArray("ok"));
    }
    void refusedDestinationClosesTheClientAndKeepsTheRuleActive() {
        auto rig = connect(m_srv);
        QVERIFY(rig);
        const auto id = rig->add(localRule("dead", freePort()));
        QVERIFY(!id.empty());
        Conn c;
        QVERIFY(c.open("127.0.0.1", rig->service->status(id)->boundPort));
        QVERIFY(c.waitClosed(15000));
        QTRY_VERIFY_WITH_TIMEOUT(rig->service->status(id)->failedConnections >= 1, 5000);
        QVERIFY(!rig->service->status(id)->lastConnectionError.empty());
        QCOMPARE(rig->service->status(id)->state, ForwardState::Active);
        QTRY_COMPARE_WITH_TIMEOUT(rig->service->status(id)->activeConnections, 0u, 5000);
    }
    void connectionLimitPerRuleRefusesExtraClients() {
        ForwardLimits limits;
        limits.maxConnectionsPerRule = 2;
        auto rig = connect(m_srv, limits);
        QVERIFY(rig);
        const auto id = rig->add(localRule("limited", m_echo.port()));
        const quint16 port = rig->service->status(id)->boundPort;
        Conn a, b, c;
        QVERIFY(a.open("127.0.0.1", port));
        QVERIFY(b.open("127.0.0.1", port));
        QVERIFY(a.sendAll("1"));
        QCOMPARE(a.recvExactly(1), QByteArray("1"));
        QVERIFY(b.sendAll("2"));
        QCOMPARE(b.recvExactly(1), QByteArray("2"));
        QVERIFY(c.open("127.0.0.1", port));
        QVERIFY(c.waitClosed(10000));
        QTRY_VERIFY_WITH_TIMEOUT(rig->service->status(id)->rejectedConnections >= 1, 5000);
        a.close();
        QTRY_COMPARE_WITH_TIMEOUT(rig->service->status(id)->activeConnections, 1u, 10000);
        Conn d;
        QVERIFY(d.open("127.0.0.1", port));
        QVERIFY(d.sendAll("3"));
        QCOMPARE(d.recvExactly(1), QByteArray("3"));  // capacity returned
    }
    void ipv6LoopbackBindAndDestination() {
        EchoServer echo6;
        if (!echo6.start("::1")) QSKIP("IPv6 loopback is not available");
        auto rig = connect(m_srv);
        QVERIFY(rig);
        ForwardRule r = localRule("v6", echo6.port(), "::1");
        r.bindAddress = "::1";
        const auto id = rig->add(r);
        QVERIFY(!id.empty());
        Conn c;
        QVERIFY(c.open("::1", rig->service->status(id)->boundPort));
        QVERIFY(c.sendAll("six"));
        QCOMPARE(c.recvExactly(3), QByteArray("six"));
    }

    // ------------------------------------------------------------------------------------------ remote forwarding
    void remoteForwardAcceptsOnTheServerAndReachesTheLocalDestination() {
        auto rig = connect(m_srv);
        QVERIFY(rig);
        const auto id = rig->add(remoteRule("rev", m_echo.port()));
        QVERIFY(!id.empty());
        const auto st = rig->service->status(id);
        QVERIFY2(st->boundPort != 0, "the server-chosen port is reported");
        Conn c;  // the "remote client" connects to the port the *server* listens on
        QVERIFY(c.open("127.0.0.1", st->boundPort));
        const QByteArray payload = sftptest::pseudoRandom(300000, 7);
        QVERIFY(c.sendAll(payload));
        QCOMPARE(c.recvExactly(static_cast<std::size_t>(payload.size())), payload);
        QTRY_COMPARE_WITH_TIMEOUT(rig->service->status(id)->totalConnections, std::uint64_t(1), 5000);
    }
    void remoteForwardRejectionIsReportedAndOtherRulesKeepWorking() {
        auto rig = connect(m_noRemote);
        QVERIFY(rig);
        const auto bad = rig->add(remoteRule("rejected", m_echo.port()), ForwardState::Failed);
        QVERIFY(!bad.empty());
        QCOMPARE(rig->service->status(bad)->error.kind, SshErrorKind::ForwardRejected);
        const auto good = rig->add(localRule("still-fine", m_echo.port()));
        QVERIFY(!good.empty());
        QCOMPARE(rig->service->state(), ServiceState::Ready);  // authentication success is not forwarding success
    }
    void remoteForwardToAClosedLocalPortDropsTheServerSideConnection() {
        auto rig = connect(m_srv);
        QVERIFY(rig);
        const auto id = rig->add(remoteRule("rev-dead", freePort()));
        QVERIFY(!id.empty());
        Conn c;
        QVERIFY(c.open("127.0.0.1", rig->service->status(id)->boundPort));
        QVERIFY(c.waitClosed(10000));
        QTRY_VERIFY_WITH_TIMEOUT(rig->service->status(id)->failedConnections >= 1, 5000);
    }
    void stoppingARemoteForwardCancelsItOnTheServer() {
        auto rig = connect(m_srv);
        QVERIFY(rig);
        const auto id = rig->add(remoteRule("cancel-me", m_echo.port()));
        const quint16 port = rig->service->status(id)->boundPort;
        QVERIFY(sshtest::tcpPortAccepts(port));
        QVERIFY(rig->service->stopRule(id));
        QVERIFY(rig->waitRule(id, ForwardState::Stopped));
        QTRY_VERIFY_WITH_TIMEOUT(!sshtest::tcpPortAccepts(port), 5000);
    }

    // ------------------------------------------------------------------------------------------ dynamic / SOCKS5
    void socksConnectsByIpv4DomainAndIpv6() {
        auto rig = connect(m_srv);
        QVERIFY(rig);
        const auto id = rig->add(dynamicRule("socks"));
        QVERIFY(!id.empty());
        const quint16 proxy = rig->service->status(id)->boundPort;
        {
            Conn c;
            QCOMPARE(socksConnect(c, proxy, ipv4Bytes(127, 0, 0, 1), 1, m_echo.port()), 0);
            QVERIFY(c.sendAll("via ipv4"));
            QCOMPARE(c.recvExactly(8), QByteArray("via ipv4"));
        }
        {
            Conn c;
            QCOMPARE(socksConnect(c, proxy, "localhost", 3, m_echo.port()), 0);
            QVERIFY(c.sendAll("via name"));
            QCOMPARE(c.recvExactly(8), QByteArray("via name"));
        }
        EchoServer echo6;
        if (echo6.start("::1")) {
            Conn c;
            QByteArray v6(16, 0);
            v6[15] = 1;
            QCOMPARE(socksConnect(c, proxy, v6, 4, echo6.port()), 0);
            QVERIFY(c.sendAll("via ipv6"));
            QCOMPARE(c.recvExactly(8), QByteArray("via ipv6"));
        } else {
            qInfo() << "IPv6 loopback unavailable: SOCKS IPv6 case skipped";
        }
    }
    void socksReportsRefusedConnectionsAndUnsupportedCommands() {
        auto rig = connect(m_srv);
        QVERIFY(rig);
        const auto id = rig->add(dynamicRule("socks-errors"));
        const quint16 proxy = rig->service->status(id)->boundPort;
        {
            Conn c;
            const int code = socksConnect(c, proxy, ipv4Bytes(127, 0, 0, 1), 1, freePort());
            qInfo() << "refused destination reported as:" << QString::fromStdString(rig->service->status(id)->lastConnectionError);
            QCOMPARE(code, 5);  // connection refused
        }
        {
            Conn c;  // UDP ASSOCIATE is not supported
            QVERIFY(c.open("127.0.0.1", proxy));
            QVERIFY(c.sendAll(QByteArray("\x05\x01\x00", 3)));
            QCOMPARE(c.recvExactly(2), QByteArray("\x05\x00", 2));
            QVERIFY(c.sendAll(QByteArray("\x05\x03\x00\x01\x7f\x00\x00\x01\x00\x50", 10)));
            const QByteArray reply = c.recvExactly(10);
            QCOMPARE(reply.size(), 10);
            QCOMPARE(int(static_cast<quint8>(reply[1])), 7);
            QVERIFY(c.waitClosed());
        }
        {
            Conn c;  // not SOCKS at all
            QVERIFY(c.open("127.0.0.1", proxy));
            QVERIFY(c.sendAll("GET / HTTP/1.1\r\nHost: x\r\n\r\n"));
            QVERIFY(c.waitClosed());
        }
        QCOMPARE(rig->service->status(id)->state, ForwardState::Active);
    }
    void socksServesManySimultaneousClients() {
        auto rig = connect(m_srv);
        QVERIFY(rig);
        const auto id = rig->add(dynamicRule("socks-many"));
        const quint16 proxy = rig->service->status(id)->boundPort;
        constexpr int kClients = 24;
        std::vector<std::unique_ptr<Conn>> clients;
        for (int i = 0; i < kClients; ++i) {
            clients.push_back(std::make_unique<Conn>());
            QCOMPARE(socksConnect(*clients.back(), proxy, ipv4Bytes(127, 0, 0, 1), 1, m_echo.port()), 0);
        }
        QTRY_COMPARE_WITH_TIMEOUT(rig->service->status(id)->activeConnections, std::uint32_t(kClients), 5000);
        for (int i = 0; i < kClients; ++i) {
            QVERIFY(clients[i]->sendAll(sftptest::pseudoRandom(5000 + i, 100 + i)));
        }
        for (int i = 0; i < kClients; ++i) {
            const QByteArray payload = sftptest::pseudoRandom(5000 + i, 100 + i);
            QCOMPARE(clients[i]->recvExactly(static_cast<std::size_t>(payload.size())), payload);  // no cross-talk
        }
    }
    void socksConnectionLimitRefusesNewClients() {
        ForwardLimits limits;
        limits.maxSocksConnections = 3;
        auto rig = connect(m_srv, limits);
        QVERIFY(rig);
        const auto id = rig->add(dynamicRule("socks-limit"));
        const quint16 proxy = rig->service->status(id)->boundPort;
        std::vector<std::unique_ptr<Conn>> held;
        for (int i = 0; i < 3; ++i) {
            held.push_back(std::make_unique<Conn>());
            QCOMPARE(socksConnect(*held.back(), proxy, ipv4Bytes(127, 0, 0, 1), 1, m_echo.port()), 0);
        }
        Conn extra;
        QVERIFY(extra.open("127.0.0.1", proxy));
        QVERIFY(extra.waitClosed(10000));
        QTRY_VERIFY_WITH_TIMEOUT(rig->service->status(id)->rejectedConnections >= 1, 5000);
        held.pop_back();
        QTRY_COMPARE_WITH_TIMEOUT(rig->service->status(id)->activeConnections, 2u, 10000);
        Conn again;
        QCOMPARE(socksConnect(again, proxy, ipv4Bytes(127, 0, 0, 1), 1, m_echo.port()), 0);
    }
    void silentSocksClientsTimeOut() {
        ForwardLimits limits;
        limits.socksHandshakeTimeout = std::chrono::milliseconds(700);
        auto rig = connect(m_srv, limits);
        QVERIFY(rig);
        const auto id = rig->add(dynamicRule("socks-slow"));
        Conn c;
        QVERIFY(c.open("127.0.0.1", rig->service->status(id)->boundPort));
        QVERIFY(c.waitClosed(10000));
        QTRY_COMPARE_WITH_TIMEOUT(rig->service->status(id)->activeConnections, 0u, 5000);
    }

    // ------------------------------------------------------------------------------------------ volume
    void transfersOf1KBand1MBand10MBMatchExactly() {
        auto rig = connect(m_srv);
        QVERIFY(rig);
        const auto id = rig->add(localRule("bulk", m_echo.port()));
        const quint16 port = rig->service->status(id)->boundPort;
        for (qint64 size : {qint64(1024), qint64(1) << 20, qint64(10) << 20}) {
            Conn c;
            QVERIFY(c.open("127.0.0.1", port));
            const auto r = echoRoundTrip(c, size);
            QVERIFY2(r.ok, qPrintable(QStringLiteral("size %1: received %2").arg(size).arg(r.received)));
            QCOMPARE(r.receivedHash, r.sentHash);
            qInfo().noquote() << QStringLiteral("local forward %1 bytes (up+down) in %2 s, working set +%3 MiB")
                                     .arg(size).arg(r.seconds, 0, 'f', 2).arg(r.workingSetGrowthMiB, 0, 'f', 1);
        }
    }
    void hundredMegabytesThroughALocalForwardWithBoundedMemory() {
        auto rig = connect(m_srv);
        QVERIFY(rig);
        const auto id = rig->add(localRule("huge", m_echo.port()));
        Conn c;
        QVERIFY(c.open("127.0.0.1", rig->service->status(id)->boundPort));
        const auto r = echoRoundTrip(c, qint64(100) << 20, 300000);
        QVERIFY2(r.ok, qPrintable(QStringLiteral("received %1").arg(r.received)));
        qInfo().noquote() << QStringLiteral("100 MB local forward round trip: %1 s (%2 MB/s each way), working set +%3 MiB")
                                 .arg(r.seconds, 0, 'f', 1).arg(104.857600 / r.seconds, 0, 'f', 1).arg(r.workingSetGrowthMiB, 0, 'f', 1);
#if !defined(__SANITIZE_ADDRESS__)
        QVERIFY2(r.workingSetGrowthMiB < 48.0, qPrintable(QStringLiteral("memory grew %1 MiB").arg(r.workingSetGrowthMiB)));
#endif
        QVERIFY(rig->service->bufferedBytes() <= rig->service->limits().maxTotalBufferedBytes);
    }
    void aSlowReaderCannotGrowMemoryWithoutBound() {
        auto rig = connect(m_srv);
        QVERIFY(rig);
        const auto id = rig->add(localRule("slow-reader", m_echo.port()));
        Conn c;
        QVERIFY(c.open("127.0.0.1", rig->service->status(id)->boundPort));
        const double before = sftptest::workingSetMiB();
        // Push up to 40 MB and never read the echo. Buffers fill and the sender is throttled.
        const QByteArray block = sftptest::pseudoRandom(1 << 20);
        qint64 sent = 0;
        const qint64 end = nowMs() + 4000;
        while (nowMs() < end && sent < (40 << 20)) {
            net::IoStatus st;
            const long n = net::sendSome(c.handle(), block.constData(), static_cast<std::size_t>(block.size()), st);
            if (n > 0) sent += n; else Sleep(2);
        }
        const double growth = sftptest::workingSetMiB() - before;
        qInfo().noquote() << QStringLiteral("slow reader: %1 MiB accepted before backpressure, working set +%2 MiB, service buffers %3 KiB")
                                 .arg(sent >> 20).arg(growth, 0, 'f', 1).arg(rig->service->bufferedBytes() / 1024);
        QVERIFY(sent < (40 << 20));  // the sender was throttled
        QVERIFY(rig->service->bufferedBytes() <= rig->service->limits().maxTotalBufferedBytes);
#if !defined(__SANITIZE_ADDRESS__)
        QVERIFY2(growth < 40.0, qPrintable(QString("grew %1 MiB").arg(growth)));
#endif
    }

    // ------------------------------------------------------------------------------------------ lifecycle
    void stopIsPromptClosesStreamsAndTheRuleCanRestart() {
        auto rig = connect(m_srv);
        QVERIFY(rig);
        const auto id = rig->add(localRule("cycle", m_echo.port()));
        const quint16 port = rig->service->status(id)->boundPort;
        Conn c;
        QVERIFY(c.open("127.0.0.1", port));
        QVERIFY(c.sendAll("x"));
        QCOMPARE(c.recvExactly(1), QByteArray("x"));
        const qint64 t0 = nowMs();
        QVERIFY(rig->service->stopRule(id));
        QVERIFY(rig->waitRule(id, ForwardState::Stopped, 5000));
        const qint64 latency = nowMs() - t0;
        QVERIFY2(latency < 2000, qPrintable(QString("stop took %1 ms").arg(latency)));
        QVERIFY(c.waitClosed(5000));
        QVERIFY(!sshtest::tcpPortAccepts(port));
        QCOMPARE(rig->service->status(id)->activeConnections, 0u);
        qInfo() << "rule stop latency ms:" << latency;
        QVERIFY(rig->service->startRule(id));
        QVERIFY(rig->waitRule(id, ForwardState::Active));
        Conn d;
        QVERIFY(d.open("127.0.0.1", rig->service->status(id)->boundPort));
        QVERIFY(d.sendAll("y"));
        QCOMPARE(d.recvExactly(1), QByteArray("y"));
        QVERIFY(rig->service->removeRule(id));
        QTRY_VERIFY_WITH_TIMEOUT(rig->service->rules().empty(), 5000);
    }
    void stoppingWhileTransferringEndsTheTransferPromptly() {
        auto rig = connect(m_srv);
        QVERIFY(rig);
        const auto id = rig->add(localRule("busy-stop", m_echo.port()));
        Conn c;
        QVERIFY(c.open("127.0.0.1", rig->service->status(id)->boundPort));
        std::atomic<bool> go{true};
        std::thread pusher([&] {
            const QByteArray block = sftptest::pseudoRandom(1 << 20);
            while (go) {
                if (!c.sendAll(block, 3000)) break;
            }
        });
        QTRY_VERIFY_WITH_TIMEOUT(rig->service->bytesForwarded() > (1 << 20), 15000);
        const qint64 t0 = nowMs();
        QVERIFY(rig->service->stopRule(id));
        QVERIFY(rig->waitRule(id, ForwardState::Stopped, 5000));
        QVERIFY2(nowMs() - t0 < 2500, "stopping a busy rule is prompt");
        go = false;
        pusher.join();
        QCOMPARE(rig->service->state(), ServiceState::Ready);
    }
    void gracefulCloseStopsEveryRuleAndCancelsRemoteForwards() {
        auto rig = connect(m_srv);
        QVERIFY(rig);
        const auto l = rig->add(localRule("l", m_echo.port()));
        const auto r = rig->add(remoteRule("r", m_echo.port()));
        const quint16 localPort = rig->service->status(l)->boundPort;
        const quint16 remotePort = rig->service->status(r)->boundPort;
        Conn c;
        QVERIFY(c.open("127.0.0.1", localPort));
        rig->service->close();
        QVERIFY(rig->service->waitForFinished(std::chrono::milliseconds(10000)));
        QCOMPARE(rig->service->status(l)->state, ForwardState::Stopped);
        QCOMPARE(rig->service->status(r)->state, ForwardState::Stopped);
        QVERIFY(rig->error().kind == SshErrorKind::None);
        QVERIFY(c.waitClosed(5000));
        QVERIFY(!sshtest::tcpPortAccepts(localPort));
        QTRY_VERIFY_WITH_TIMEOUT(!sshtest::tcpPortAccepts(remotePort), 5000);
    }
    void immediateShutdownWithBusyStreamsIsBounded() {
        auto rig = connect(m_srv);
        QVERIFY(rig);
        const auto id = rig->add(localRule("shutdown", m_echo.port()));
        std::vector<std::unique_ptr<Conn>> conns;
        for (int i = 0; i < 20; ++i) {
            conns.push_back(std::make_unique<Conn>());
            QVERIFY(conns.back()->open("127.0.0.1", rig->service->status(id)->boundPort));
            QVERIFY(conns.back()->sendAll(sftptest::pseudoRandom(200000, static_cast<quint64>(i + 1))));
        }
        QTRY_VERIFY_WITH_TIMEOUT(rig->service->activeStreams() >= 10, 10000);
        const qint64 t0 = nowMs();
        rig->service->requestDisconnect();
        QVERIFY(rig->service->waitForFinished(std::chrono::milliseconds(5000)));
        qInfo() << "shutdown latency with 20 busy streams ms:" << (nowMs() - t0);
        QCOMPARE(rig->service->activeStreams(), 0u);
        QCOMPARE(rig->service->bufferedBytes(), std::size_t(0));
    }
    void sshConnectionLossFailsEveryRuleAndClosesEverySocket() {
        sshtest::PyServer victim;
        QVERIFY(victim.start({"--host-key", m_dir.filePath("hk-victim"), "--password", kPassword, "--forwarding"}));
        auto rig = connect(victim);
        QVERIFY(rig);
        const auto l = rig->add(localRule("loss-l", m_echo.port()));
        const auto d = rig->add(dynamicRule("loss-d"));
        const auto r = rig->add(remoteRule("loss-r", m_echo.port()));
        const quint16 lp = rig->service->status(l)->boundPort, dp = rig->service->status(d)->boundPort;
        Conn open;
        QVERIFY(open.open("127.0.0.1", lp));
        QVERIFY(open.sendAll("alive"));
        QCOMPARE(open.recvExactly(5), QByteArray("alive"));
        victim.stop();  // the whole server process is gone
        QVERIFY(rig->waitFor([&] { return rig->finished(); }, 30000));
        QVERIFY(rig->error().kind != SshErrorKind::None);
        for (const auto& id : {l, d, r}) {
            QCOMPARE(rig->service->status(id)->state, ForwardState::Failed);
            QVERIFY(!rig->service->status(id)->error.message.empty());
        }
        QVERIFY(open.waitClosed(5000));         // existing stream terminated
        QVERIFY(!sshtest::tcpPortAccepts(lp));  // listeners cleaned up
        QVERIFY(!sshtest::tcpPortAccepts(dp));
        QCOMPARE(rig->service->activeStreams(), 0u);
        QCOMPARE(rig->service->state(), ServiceState::Closed);
        QCOMPARE(rig->service->rules().size(), std::size_t(3));  // definitions survive for a manual restart
    }
    void repeatedConnectStartStopDoesNotLeakThreadsOrHandles() {
        {  // warm up: first use creates lazily initialised resources
            auto rig = connect(m_srv);
            QVERIFY(rig);
            QVERIFY(!rig->add(localRule("warm", m_echo.port())).empty());
        }
        QTest::qWait(500);
        const DWORD threads = processThreadCount();
        const DWORD handles = processHandleCount();
        for (int i = 0; i < 12; ++i) {
            auto rig = connect(m_srv);
            QVERIFY(rig);
            const auto id = rig->add(localRule("leak", m_echo.port()));
            QVERIFY(!id.empty());
            Conn c;
            QVERIFY(c.open("127.0.0.1", rig->service->status(id)->boundPort));
            QVERIFY(c.sendAll("z"));
            QCOMPARE(c.recvExactly(1), QByteArray("z"));
            QVERIFY(rig->service->stopRule(id));
            QVERIFY(rig->waitRule(id, ForwardState::Stopped));
        }
        QTest::qWait(1000);
        qInfo() << "threads" << threads << "->" << processThreadCount() << " handles" << handles << "->" << processHandleCount();
        QVERIFY2(processThreadCount() <= threads + 2, "worker threads leaked");
        QVERIFY2(processHandleCount() <= handles + 30, "handles/sockets leaked");
    }
    void forwardedPayloadNeverAppearsInTheLog() {
        auto rig = connect(m_srv);
        QVERIFY(rig);
        const auto id = rig->add(localRule("sentinel", m_echo.port()));
        Conn c;
        QVERIFY(c.open("127.0.0.1", rig->service->status(id)->boundPort));
        QVERIFY(c.sendAll(kSentinel));
        QCOMPARE(c.recvExactly(std::strlen(kSentinel)), QByteArray(kSentinel));
        Conn s;
        const auto sid = rig->add(dynamicRule("sentinel-socks"));
        QCOMPARE(socksConnect(s, rig->service->status(sid)->boundPort, "localhost", 3, m_echo.port()), 0);
        QVERIFY(s.sendAll(kSentinel));
        QCOMPARE(s.recvExactly(std::strlen(kSentinel)), QByteArray(kSentinel));
        // the scan itself runs in cleanupTestCase over the log of the whole run
    }
    void invalidRulesAreRejectedUpFront() {
        auto rig = connect(m_srv);
        QVERIFY(rig);
        auto exposed = localRule("exposed", m_echo.port());
        exposed.bindAddress = "0.0.0.0";
        QVERIFY(rig->service->addRule(exposed));  // needs an explicit opt-in
        exposed.allowExternalBind = true;
        QVERIFY(!rig->service->addRule(exposed));
        QVERIFY(rig->service->addRule(localRule("bad", 0)));
        ForwardRule twin = localRule("twin", m_echo.port());
        twin.id = "fixed";
        QVERIFY(!rig->service->addRule(twin));
        QVERIFY(rig->service->addRule(twin));  // duplicate id
    }
};

QTEST_GUILESS_MAIN(ForwardingServiceTest)
#include "test_forwarding_service.moc"
