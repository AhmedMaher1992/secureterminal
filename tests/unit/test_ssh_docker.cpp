// Docker-backed validation against a real Linux OpenSSH server (tests/ssh/docker): SFTP round trips, local / remote /
// dynamic forwarding, one- and two-hop ProxyJump chains. Every container publishes its port on 127.0.0.1 only, uses a
// key generated for this run, and is removed in cleanupTestCase. The whole suite skips (visibly) without Docker.
#include <QtTest>

#include "fwd_fixture.h"
#include "sftp_fixture.h"
#include "ssh_fixture.h"

using namespace fwdtest;
using namespace sftptest;
using namespace sshtest;
using st::ssh::AuthMethodKind;
using st::ssh::HostKeyPolicy;

namespace {

constexpr int kEchoPort = 7000;  // BusyBox `nc -lk -e cat` inside the containers

std::optional<SftpPath> rp(const QString& p) { return SftpPath::parse(p.toStdString()); }

QString errText(const std::optional<SftpOperationResult>& r) {
    if (!r) return "timeout";
    return QString::fromStdString(r->error.message);
}

bool startEcho(const DockerSshd& c) {
    // -lk with -e keeps listening; setsid detaches it from the exec session.
    if (!c.exec(QString("setsid nc -lk -p %1 -e cat >/dev/null 2>&1 < /dev/null &").arg(kEchoPort)).ok()) return false;
    for (int i = 0; i < 50; ++i) {
        if (c.exec(QString("nc -z 127.0.0.1 %1").arg(kEchoPort)).ok()) return true;
        QThread::msleep(100);
    }
    return false;
}

}  // namespace

class TestSshDocker : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    std::optional<KeyPair> m_key;
    DockerSshd m_server;  // published on 127.0.0.1
    DockerNetwork m_net;
    DockerSshd m_jump;    // published, also attached to m_net as "jump"
    DockerSshd m_target;  // only on m_net as "target": unreachable from the host
    // Two hops: m_jump -> m_hop2 ("hop2" on m_net and m_net2) -> m_deep ("deep", only on m_net2, which m_jump cannot see)
    DockerNetwork m_net2;
    DockerSshd m_hop2;
    DockerSshd m_deep;
    EchoServer m_localEcho;

    st::ssh::SshSessionConfig keyConfig(quint16 port, const QString& host = "127.0.0.1") const {
        auto c = localConfig(port, DockerSshd::userName(), {{AuthMethodKind::PublicKey, m_key->privatePath.toStdString()}});
        c.host = host.toStdString();
        c.hostKeyPolicy = HostKeyPolicy::AcceptNew;
        c.timeouts.connect = std::chrono::milliseconds(15000);
        return c;
    }
    std::shared_ptr<ScriptedInteraction> interaction() const {
        auto in = std::make_shared<ScriptedInteraction>();
        in->hostKey = st::ssh::HostKeyDecision::AcceptOnce;
        return in;
    }
    st::ssh::SshSessionConfig jumpConfig() const {
        auto c = keyConfig(22, "target");
        st::ssh::JumpHop h;
        h.host = "127.0.0.1";
        h.port = m_jump.port();
        h.username = DockerSshd::userName().toStdString();
        h.authMethods = {{AuthMethodKind::PublicKey, m_key->privatePath.toStdString()}};
        c.jumpChain.push_back(h);
        return c;
    }
    st::ssh::JumpHop hop(const QString& host, quint16 port) const {
        st::ssh::JumpHop h;
        h.host = host.toStdString();
        h.port = port;
        h.username = DockerSshd::userName().toStdString();
        h.authMethods = {{AuthMethodKind::PublicKey, m_key->privatePath.toStdString()}};
        return h;
    }
    st::ssh::SshSessionConfig twoHopConfig() const {
        auto c = keyConfig(22, "deep");
        c.jumpChain = {hop("127.0.0.1", m_jump.port()), hop("hop2", 22)};
        return c;
    }
    std::unique_ptr<FwdRig> forwarder(st::ssh::SshSessionConfig c) const {
        auto rig = std::make_unique<FwdRig>(std::move(c), std::make_shared<st::security::InMemoryHostKeyStore>(), interaction());
        return rig->waitReady(60000) ? std::move(rig) : nullptr;
    }

private slots:
    void initTestCase() {
        QString why;
        if (!DockerSshd::available(&why)) {
            QSKIP(qPrintable("Docker OpenSSH tests need Docker: " + why));
        }
        QVERIFY(m_dir.isValid());
        m_key = generateKey(m_dir.path(), "docker_ed25519", "ed25519");
        QVERIFY2(m_key, "ssh-keygen is required to generate the test key");
        QVERIFY2(m_server.start(*m_key), "the OpenSSH container did not start");
        QVERIFY(startEcho(m_server));
        QVERIFY(m_net.create());
        QVERIFY(m_target.start(*m_key, false, m_net.name(), "target"));
        QVERIFY(m_jump.start(*m_key, true, m_net.name(), "jump"));
        QVERIFY(startEcho(m_target));
        QVERIFY(m_net2.create());
        QVERIFY(m_hop2.start(*m_key, false, m_net.name(), "hop2"));
        QVERIFY(m_hop2.attach(m_net2.name(), "hop2"));
        QVERIFY(m_deep.start(*m_key, false, m_net2.name(), "deep"));
        QVERIFY(startEcho(m_deep));
        QVERIFY(m_localEcho.start());
        qInfo() << "containers:" << m_server.name() << "port" << m_server.port() << "| jump" << m_jump.port() << "-> target";
    }
    void cleanupTestCase() {
        m_localEcho.stop();
        m_jump.stop();
        m_target.stop();
        m_deep.stop();
        m_hop2.stop();
        m_server.stop();
        m_net2.remove();
        m_net.remove();
    }

    // --------------------------------------------------------------------------------------------- SFTP
    void sftpUploadDownloadRenameChmodRoundTrip() {
        Rig rig(keyConfig(m_server.port()), std::make_shared<st::security::InMemoryHostKeyStore>(), interaction());
        QVERIFY(rig.ready());
        auto mk = rig.result(rig.service->makeDirectory(*rp("/home/tester/rt")));
        QVERIFY2(mk && !mk->error, qPrintable(errText(mk)));

        for (const qint64 size : {qint64(0), qint64(1), qint64(32769), qint64(3 << 20)}) {
            const QString src = m_dir.filePath(QString("src_%1.bin").arg(size));
            const QByteArray digest = writeLargeFile(src, size);
            TransferRequest up;
            up.direction = TransferDirection::Upload;
            up.localPath = src.toStdString();
            up.remotePath = *rp(QString("/home/tester/rt/up_%1.bin").arg(size));
            const TransferProgress pu = rig.waitTransfer(rig.transfer(up));
            QVERIFY2(pu.state == TransferState::Completed, pu.error.message.c_str());
            // Independent check on the server side, not through the code under test.
            const auto remoteSum = m_server.exec(QString("sha256sum /home/tester/rt/up_%1.bin").arg(size));
            QCOMPARE(remoteSum.out.left(64), digest);

            auto ren = rig.result(rig.service->rename(up.remotePath, *rp(QString("/home/tester/rt/renamed_%1.bin").arg(size))));
            QVERIFY2(ren && !ren->error, qPrintable(errText(ren)));
            QVERIFY(!m_server.exec(QString("test -e /home/tester/rt/up_%1.bin").arg(size)).ok());

            auto ch = rig.result(rig.service->setPermissions(*rp(QString("/home/tester/rt/renamed_%1.bin").arg(size)), 0640));
            QVERIFY2(ch && !ch->error, qPrintable(errText(ch)));
            QCOMPARE(m_server.exec(QString("stat -c %a /home/tester/rt/renamed_%1.bin").arg(size)).out.trimmed(), QByteArray("640"));
            auto st = rig.result(rig.service->stat(*rp(QString("/home/tester/rt/renamed_%1.bin").arg(size))));
            QVERIFY(st && st->info && st->info->permissions.known);
            QCOMPARE(st->info->permissions.bits(), 0640u);
            QCOMPARE(st->info->size, static_cast<std::uint64_t>(size));

            TransferRequest down;
            down.direction = TransferDirection::Download;
            down.remotePath = *rp(QString("/home/tester/rt/renamed_%1.bin").arg(size));
            down.localPath = m_dir.filePath(QString("down_%1.bin").arg(size)).toStdString();
            const TransferProgress pd = rig.waitTransfer(rig.transfer(down));
            QVERIFY2(pd.state == TransferState::Completed, pd.error.message.c_str());
            QCOMPARE(sha256(QString::fromStdString(down.localPath)), digest);
        }
        QCOMPARE(m_server.exec("ls -A /home/tester/rt | grep -c stpart").out.trimmed(), QByteArray("0"));
        auto del = rig.result(rig.service->remove(*rp("/home/tester/rt"), true));
        QVERIFY2(del && !del->error, qPrintable(errText(del)));
        QVERIFY(!m_server.exec("test -e /home/tester/rt").ok());
    }

    // --------------------------------------------------------------------------------------- forwarding
    void localForwardReachesAServiceInsideTheContainer() {
        auto rig = forwarder(keyConfig(m_server.port()));
        QVERIFY(rig);
        const auto id = rig->add(localRule("echo-in-container", kEchoPort));
        QVERIFY(!id.empty());
        Conn c;
        QVERIFY(c.open("127.0.0.1", rig->service->status(id)->boundPort));
        const QByteArray payload = pseudoRandom(200000, 11);
        QVERIFY(c.sendAll(payload));
        QCOMPARE(c.recvExactly(static_cast<std::size_t>(payload.size())), payload);
        // And the container's own sshd banner through a second rule: data originates on the remote side.
        const auto banner = rig->add(localRule("sshd-banner", 22));
        Conn b;
        QVERIFY(b.open("127.0.0.1", rig->service->status(banner)->boundPort));
        QVERIFY(b.recvExactly(8).startsWith("SSH-2.0-"));
    }

    void remoteForwardIsReachableFromInsideTheContainer() {
        auto rig = forwarder(keyConfig(m_server.port()));
        QVERIFY(rig);
        const auto id = rig->add(remoteRule("back-to-host", m_localEcho.port()));
        QVERIFY(!id.empty());
        const quint16 serverPort = rig->service->status(id)->boundPort;
        QVERIFY(serverPort != 0);
        // A client inside the container talks to the server-side listener; bytes travel to the host's echo server and back.
        const auto r = m_server.exec(QString("printf 'through-remote-forward\\n' | nc -w 5 127.0.0.1 %1").arg(serverPort));
        QVERIFY2(r.ok(), r.err.constData());
        QCOMPARE(r.out.trimmed(), QByteArray("through-remote-forward"));
        QTRY_VERIFY_WITH_TIMEOUT(rig->service->status(id)->totalConnections >= 1, 5000);
        // GatewayPorts no: the server-side listener exists on the container's loopback and nowhere else.
        QVERIFY(m_server.exec(QString("netstat -ltn | grep -q '127.0.0.1:%1 '").arg(serverPort)).ok());
        QVERIFY(!m_server.exec(QString("netstat -ltn | grep ':%1 ' | grep -qv '127.0.0.1:%1 '").arg(serverPort)).ok());
    }

    void dynamicForwardResolvesNamesOnTheServerSide() {
        auto rig = forwarder(keyConfig(m_server.port()));
        QVERIFY(rig);
        const auto id = rig->add(dynamicRule("socks"));
        QVERIFY(!id.empty());
        const quint16 proxy = rig->service->status(id)->boundPort;
        Conn byIp;
        QCOMPARE(socksConnect(byIp, proxy, ipv4Bytes(127, 0, 0, 1), 1, kEchoPort), 0);
        QVERIFY(byIp.sendAll("socks-ipv4"));
        QCOMPARE(byIp.recvExactly(10), QByteArray("socks-ipv4"));
        Conn byName;  // "localhost" is resolved by the server, so this reaches the container's echo, not the host's
        QCOMPARE(socksConnect(byName, proxy, QByteArray("localhost"), 3, kEchoPort), 0);
        QVERIFY(byName.sendAll("socks-domain"));
        QCOMPARE(byName.recvExactly(12), QByteArray("socks-domain"));
        Conn refused;
        QVERIFY(socksConnect(refused, proxy, ipv4Bytes(127, 0, 0, 1), 1, 9) != 0);  // nothing listens there
    }

    // ---------------------------------------------------------------------------------------- ProxyJump
    void targetIsUnreachableWithoutTheJumpHost() {
        // The target container has no published port; "target" is only resolvable inside the Docker network.
        auto c = keyConfig(22, "target");
        c.timeouts.connect = std::chrono::milliseconds(4000);
        FwdRig rig(c, std::make_shared<st::security::InMemoryHostKeyStore>(), interaction());
        QVERIFY(rig.waitFor([&] { return rig.finished(); }, 30000));
        QVERIFY(rig.service->state() != ServiceState::Ready);
    }

    void proxyJumpChainCarriesTerminalAndForwards() {
        // Terminal through the chain: the shell must be the target's (different hostname from the jump host).
        const QByteArray jumpHost = m_jump.exec("hostname").out.trimmed();
        const QByteArray targetHost = m_target.exec("hostname").out.trimmed();
        QVERIFY(!targetHost.isEmpty() && jumpHost != targetHost);

        SshRig term(jumpConfig(), std::make_shared<st::security::InMemoryHostKeyStore>());
        term.transport.open();
        QTRY_VERIFY_WITH_TIMEOUT(term.running() || term.failed(), 60000);
        QVERIFY2(term.running(), term.failure ? term.failure->describe().c_str() : "not running");
        term.type("echo HOST_$(hostname)_$((6*7))\r");
        const std::string expected = "HOST_" + targetHost.toStdString() + "_42";
        QTRY_VERIFY_WITH_TIMEOUT(screenContains(term.term(), expected), 20000);

        // Forwarding through the chain reaches a service that only exists on the target.
        auto rig = forwarder(jumpConfig());
        QVERIFY(rig);
        QVERIFY(rig->sawNotice("jump host 1/1"));
        const auto id = rig->add(localRule("via-jump", kEchoPort));
        QVERIFY(!id.empty());
        Conn c;
        QVERIFY(c.open("127.0.0.1", rig->service->status(id)->boundPort));
        const QByteArray payload = pseudoRandom(100000, 5);
        QVERIFY(c.sendAll(payload));
        QCOMPARE(c.recvExactly(static_cast<std::size_t>(payload.size())), payload);
        // Both hops really authenticated with the run's key (OpenSSH's own log, not the client's view).
        QVERIFY(docker({"logs", m_jump.name()}).err.contains("Accepted publickey for tester"));
        QVERIFY(docker({"logs", m_target.name()}).err.contains("Accepted publickey for tester"));
    }

    // Two real OpenSSH hops (three containers). "deep" is on a network the first jump host is not attached to, so only
    // the chain jump -> hop2 -> deep reaches it.
    void twoHopProxyJumpReachesATargetBehindTwoNetworks() {
        QVERIFY2(!m_jump.exec("nc -z -w 2 deep 22").ok(), "the first jump host must not reach the final target");
        QVERIFY(m_hop2.exec("nc -z -w 2 deep 22").ok());
        const QByteArray deepHost = m_deep.exec("hostname").out.trimmed();
        QVERIFY(!deepHost.isEmpty());

        SshRig term(twoHopConfig(), std::make_shared<st::security::InMemoryHostKeyStore>());
        term.transport.open();
        QTRY_VERIFY_WITH_TIMEOUT(term.running() || term.failed(), 60000);
        QVERIFY2(term.running(), term.failure ? term.failure->describe().c_str() : "not running");
        term.type("echo DEEP_$(hostname)_$((6*7))\r");
        QTRY_VERIFY_WITH_TIMEOUT(screenContains(term.term(), "DEEP_" + deepHost.toStdString() + "_42"), 20000);

        auto rig = forwarder(twoHopConfig());
        QVERIFY(rig);
        QVERIFY(rig->sawNotice("jump host 1/2"));
        QVERIFY(rig->sawNotice("jump host 2/2"));
        const auto id = rig->add(localRule("via-two-hops", kEchoPort));
        QVERIFY(!id.empty());
        Conn c;
        QVERIFY(c.open("127.0.0.1", rig->service->status(id)->boundPort));
        const QByteArray payload = pseudoRandom(200000, 9);
        QVERIFY(c.sendAll(payload));
        QCOMPARE(c.recvExactly(static_cast<std::size_t>(payload.size())), payload);
        for (const DockerSshd* hopContainer : {&m_jump, &m_hop2, &m_deep}) {
            QVERIFY2(docker({"logs", hopContainer->name()}).err.contains("Accepted publickey for tester"),
                     qPrintable(hopContainer->name()));
        }
    }
};

QTEST_MAIN(TestSshDocker)
#include "test_ssh_docker.moc"
