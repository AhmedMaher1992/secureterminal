#include <winsock2.h>
#include <ws2tcpip.h>

#include <QtTest>
#include <thread>

#include "ssh/SshConnection.h"
#include "ssh_fixture.h"

using namespace st::ssh;
using namespace st::ssh::net;

namespace {

// A loopback listener (IPv4 or IPv6) on an ephemeral port.
struct Listener {
    SOCKET s = INVALID_SOCKET;
    quint16 port = 0;
    explicit Listener(bool v6 = false) {
        WSADATA d;
        WSAStartup(MAKEWORD(2, 2), &d);
        s = socket(v6 ? AF_INET6 : AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (v6) {
            sockaddr_in6 a{};
            a.sin6_family = AF_INET6;
            a.sin6_addr = in6addr_loopback;
            if (bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) { closesocket(s); s = INVALID_SOCKET; return; }
            int len = sizeof a;
            getsockname(s, reinterpret_cast<sockaddr*>(&a), &len);
            port = ntohs(a.sin6_port);
        } else {
            sockaddr_in a{};
            a.sin_family = AF_INET;
            a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a);
            int len = sizeof a;
            getsockname(s, reinterpret_cast<sockaddr*>(&a), &len);
            port = ntohs(a.sin_port);
        }
        listen(s, 4);
    }
    ~Listener() {
        if (s != INVALID_SOCKET) closesocket(s);
    }
    bool ok() const { return s != INVALID_SOCKET; }
};

// QVERIFY2 evaluates its message argument even when the check passes, so it must be safe to call.
std::string errorText(const std::variant<UniqueSocket, SshError>& r) {
    const auto* e = std::get_if<SshError>(&r);
    return e != nullptr ? e->describe() : std::string("connected");
}

ConnectOptions to(const char* host, quint16 port, int ms = 3000) {
    ConnectOptions o;
    o.host = host;
    o.port = port;
    o.timeout = std::chrono::milliseconds(ms);
    return o;
}

}  // namespace

class TestSshLib : public QObject {
    Q_OBJECT
private slots:
    void libraryVersionIsPinned() { QVERIFY(QString::fromStdString(libraryVersion()).startsWith("0.11")); }

    // ----- networking
    void connectsToIpv4Loopback() {
        Listener l;
        std::stop_source stop;
        auto r = connectTcp(to("127.0.0.1", l.port), stop.get_token());
        QVERIFY(std::holds_alternative<UniqueSocket>(r));
    }
    void connectsToIpv6Loopback() {
        Listener l(true);
        if (!l.ok()) QSKIP("IPv6 loopback is not available");
        std::stop_source stop;
        try {
            auto r = connectTcp(to("::1", l.port), stop.get_token());
            QVERIFY2(std::holds_alternative<UniqueSocket>(r), errorText(r).c_str());
        } catch (const std::exception& e) {
            QFAIL(e.what());
        }
    }
    void resolvesLocalhostName() {
        Listener l;
        std::stop_source stop;
        auto r = connectTcp(to("localhost", l.port), stop.get_token());  // may try ::1 first, then 127.0.0.1
        QVERIFY2(std::holds_alternative<UniqueSocket>(r), errorText(r).c_str());
    }
    void socketOptionsAreSet() {
        Listener l;
        std::stop_source stop;
        auto o = to("127.0.0.1", l.port);
        o.keepalive = true;
        o.keepaliveInterval = std::chrono::seconds(20);
        auto r = connectTcp(o, stop.get_token());
        QVERIFY(std::holds_alternative<UniqueSocket>(r));
        const SOCKET s = static_cast<SOCKET>(std::get<UniqueSocket>(r).get());
        int keep = 0, nodelay = 0, len = sizeof keep;
        getsockopt(s, SOL_SOCKET, SO_KEEPALIVE, reinterpret_cast<char*>(&keep), &len);
        len = sizeof nodelay;
        getsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<char*>(&nodelay), &len);
        QCOMPARE(keep, 1);
        QVERIFY(nodelay != 0);
    }
    void connectionRefused() {
        quint16 port;
        { Listener l; port = l.port; }  // closed again: nothing listens
        std::stop_source stop;
        auto r = connectTcp(to("127.0.0.1", port), stop.get_token());
        QVERIFY(std::holds_alternative<SshError>(r));
        QCOMPARE(std::get<SshError>(r).kind, SshErrorKind::ConnectionRefused);
        QVERIFY(!std::get<SshError>(r).detail.empty());  // Winsock code + text are preserved
    }
    void dnsFailure() {
        std::stop_source stop;
        QElapsedTimer t;
        t.start();
        auto r = connectTcp(to("no-such-host.invalid", 22, 8000), stop.get_token());
        QVERIFY(std::holds_alternative<SshError>(r));
        QCOMPARE(std::get<SshError>(r).kind, SshErrorKind::DnsFailure);
        QVERIFY2(t.elapsed() < 9000, "DNS failure must respect the timeout");
    }
    void connectTimeoutIsEnforced() {
        // TEST-NET-1 (RFC 5737) is never routed: SYNs go unanswered (or the network reports it unreachable).
        std::stop_source stop;
        QElapsedTimer t;
        t.start();
        auto r = connectTcp(to("192.0.2.1", 22, 1500), stop.get_token());
        QVERIFY(std::holds_alternative<SshError>(r));
        const auto kind = std::get<SshError>(r).kind;
        QVERIFY2(kind == SshErrorKind::ConnectTimeout || kind == SshErrorKind::NetworkUnreachable, std::string(toString(kind)).c_str());
        QVERIFY2(t.elapsed() < 4000, "the timeout was not honoured");
    }
    void connectCanBeCancelledPromptly() {
        std::stop_source stop;
        std::thread canceller([&] {
            QThread::msleep(300);
            stop.request_stop();
        });
        QElapsedTimer t;
        t.start();
        auto r = connectTcp(to("192.0.2.1", 22, 20000), stop.get_token());
        canceller.join();
        QVERIFY(std::holds_alternative<SshError>(r));
        const auto kind = std::get<SshError>(r).kind;
        QVERIFY(kind == SshErrorKind::Cancelled || kind == SshErrorKind::NetworkUnreachable);
        QVERIFY2(t.elapsed() < 3000, "cancel must interrupt the connect");
    }
    void cancelledBeforeStartReturnsImmediately() {
        std::stop_source stop;
        stop.request_stop();
        QElapsedTimer t;
        t.start();
        auto r = connectTcp(to("192.0.2.1", 22, 20000), stop.get_token());
        QVERIFY(std::holds_alternative<SshError>(r));
        QVERIFY(t.elapsed() < 3000);
    }
    void uniqueSocketClosesAndReleases() {
        Listener l;
        std::stop_source stop;
        auto r = connectTcp(to("127.0.0.1", l.port), stop.get_token());
        auto sock = std::move(std::get<UniqueSocket>(r));
        const SocketHandle h = sock.get();
        UniqueSocket moved(std::move(sock));
        QVERIFY(!sock.valid());  // NOLINT(bugprone-use-after-move)
        QCOMPARE(moved.get(), h);
        const SocketHandle released = moved.release();
        QVERIFY(!moved.valid());
        UniqueSocket owner(released);  // closes on destruction
    }
    // Phase 13 (rc2 review 2.3): a second close of the same socket is detected instead of hitting whatever handle the
    // system may have given out meanwhile.
    void closeSocketCheckedDetectsADoubleClose() {
        WSADATA d;
        WSAStartup(MAKEWORD(2, 2), &d);
        const SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        QVERIFY(s != INVALID_SOCKET);
        int error = 0;
        QCOMPARE(closeSocketChecked(static_cast<SocketHandle>(s), &error), CloseResult::Closed);
        QCOMPARE(closeSocketChecked(static_cast<SocketHandle>(s), &error), CloseResult::NotASocket);
        QCOMPARE(error, WSAENOTSOCK);
    }

    void waiterWakesAndTimesOut() {
        SocketWaiter w;
        QElapsedTimer t;
        t.start();
        QCOMPARE(w.wait(std::chrono::milliseconds(50)), unsigned(SocketWaiter::None));
        QVERIFY(t.elapsed() >= 40);
        std::jthread th([&] { QThread::msleep(50); w.wake(); });
        QVERIFY((w.wait(std::chrono::milliseconds(3000)) & SocketWaiter::Woken) != 0);
        th.join();
        w.wake();  // a wake-up before wait() is not lost
        QVERIFY((w.wait(std::chrono::milliseconds(0)) & SocketWaiter::Woken) != 0);
    }
    void waiterReportsReadableSocket() {
        Listener l;
        std::stop_source stop;
        auto r = connectTcp(to("127.0.0.1", l.port), stop.get_token());
        auto client = std::move(std::get<UniqueSocket>(r));
        SOCKET server = accept(l.s, nullptr, nullptr);
        SocketWaiter w;
        w.attach(client.get());
        QCOMPARE(w.wait(std::chrono::milliseconds(30)), unsigned(SocketWaiter::None));
        send(server, "x", 1, 0);
        QVERIFY((w.wait(std::chrono::milliseconds(3000)) & SocketWaiter::Readable) != 0);
        closesocket(server);
    }

    // ----- keys and fingerprints (compared with the real ssh-keygen)
    void fingerprintsMatchSshKeygen_data() {
        QTest::addColumn<QString>("type");
        QTest::newRow("ed25519") << "ed25519";
        QTest::newRow("rsa") << "rsa";
        QTest::newRow("ecdsa") << "ecdsa";
    }
    void fingerprintsMatchSshKeygen() {
        if (sshtest::keygenPath().isEmpty()) QSKIP("ssh-keygen not found");
        QFETCH(QString, type);
        QTemporaryDir dir;
        auto key = sshtest::generateKey(dir.path(), "k", type);
        QVERIFY(key);
        const QString expected = sshtest::keygenFingerprint(key->publicPath);
        QVERIFY(expected.startsWith("SHA256:"));
        const auto fp = sha256Fingerprint(key->type.toStdString(), key->base64.toStdString());
        QVERIFY(fp.has_value());
        QCOMPARE(QString::fromStdString(*fp), expected);
    }
    void fingerprintRejectsGarbage() {
        QVERIFY(!sha256Fingerprint("ssh-ed25519", "not base64 !!").has_value());
        QVERIFY(!sha256Fingerprint("no-such-type", "AAAA").has_value());
        QVERIFY(!sha256Fingerprint("ssh-ed25519", "").has_value());
    }
    void detectsEncryptedPrivateKeys() {
        if (sshtest::keygenPath().isEmpty()) QSKIP("ssh-keygen not found");
        QTemporaryDir dir;
        auto plain = sshtest::generateKey(dir.path(), "plain", "ed25519");
        auto enc = sshtest::generateKey(dir.path(), "enc", "ed25519", "pass phrase");
        auto rsaPlain = sshtest::generateKey(dir.path(), "rsaplain", "rsa");
        auto rsaEnc = sshtest::generateKey(dir.path(), "rsaenc", "rsa", "pass phrase");
        QVERIFY(plain && enc && rsaPlain && rsaEnc);
        QCOMPARE(privateKeyIsEncrypted(plain->privatePath.toStdString()), std::optional<bool>(false));
        QCOMPARE(privateKeyIsEncrypted(enc->privatePath.toStdString()), std::optional<bool>(true));
        QCOMPARE(privateKeyIsEncrypted(rsaPlain->privatePath.toStdString()), std::optional<bool>(false));
        QCOMPARE(privateKeyIsEncrypted(rsaEnc->privatePath.toStdString()), std::optional<bool>(true));
        QVERIFY(!privateKeyIsEncrypted((dir.path() + "/missing").toStdString()).has_value());
        QFile junk(dir.filePath("junk"));
        QVERIFY(junk.open(QIODevice::WriteOnly));
        junk.write("this is not a key\n");
        junk.close();
        QVERIFY(!privateKeyIsEncrypted(junk.fileName().toStdString()).has_value());
        QVERIFY(!privateKeyIsEncrypted(plain->publicPath.toStdString()).has_value());  // a public key is not a private key
    }
};

QTEST_MAIN(TestSshLib)
#include "test_sshlib.moc"
