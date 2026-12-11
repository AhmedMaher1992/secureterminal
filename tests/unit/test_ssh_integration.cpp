// SSH transport integration tests against a real SSH stack (libssh client <-> asyncssh test server).
// The server is a scriptable test double started locally per run; tests skip when it is unavailable.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <psapi.h>

#include <QSignalSpy>
#include <QTimer>
#include <QtTest>
#include <functional>

#include <libssh/libssh.h>

#include "common/Logger.h"
#include "ssh/SshConnection.h"
#include "ssh_fixture.h"

using namespace st::ssh;
using namespace st::terminal;
using namespace st::security;
using namespace sshtest;

namespace {

constexpr const char* kPassword = "S3cr3t-Pa55!";
constexpr const char* kPassphrase = "Pass-Phr4se!";

bool waitFor(const std::function<bool()>& cond, int ms = 20000) {
    QElapsedTimer t;
    t.start();
    while (!cond() && t.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(2);
    }
    return cond();
}

bool settled(const SshRig& rig) { return rig.running() || rig.failed() || rig.closed(); }

std::shared_ptr<InMemoryHostKeyStore> newStore() { return std::make_shared<InMemoryHostKeyStore>(); }

}  // namespace

class TestSshIntegration : public QObject {
    Q_OBJECT
private:
    QTemporaryDir m_dir;
    PyServer m_main;  // password, keyboard-interactive and public-key accounts
    std::optional<KeyPair> m_ed, m_rsa, m_ecdsa, m_encrypted;
    QString m_hostPub;
    QString m_logPath;

    SshSessionConfig config(const QList<AuthMethod>& methods, HostKeyPolicy policy = HostKeyPolicy::AcceptNew) {
        std::vector<AuthMethod> m(methods.begin(), methods.end());
        auto c = localConfig(m_main.port(), "tester", std::move(m));
        c.hostKeyPolicy = policy;
        return c;
    }
    static AuthMethod pw() { return {AuthMethodKind::Password, {}}; }
    static AuthMethod kbd() { return {AuthMethodKind::KeyboardInteractive, {}}; }
    static AuthMethod key(const KeyPair& k) { return {AuthMethodKind::PublicKey, k.privatePath.toStdString()}; }

    // Opens a rig that logs in with the password and shows the server's READY line.
    std::unique_ptr<SshRig> openPasswordSession(int cols = 100, int rows = 30, int scrollback = 200000) {
        auto rig = std::make_unique<SshRig>(config({pw()}), newStore(), cols, rows, scrollback);
        rig->transport.setCredentials(SecureString(kPassword), SecureString());
        rig->transport.open();
        if (!waitFor([&] { return settled(*rig); }) || !rig->running() || !waitFor([&] { return screenContains(rig->term(), "READY"); })) {
            qWarning() << "session did not reach READY:" << (rig->failure ? QString::fromStdString(rig->failure->describe()) : QString());
            return nullptr;
        }
        return rig;
    }

private slots:
    void initTestCase() {
        qRegisterMetaType<st::terminal::TransportState>();
        qunsetenv("SSH_AUTH_SOCK");
        if (pythonWithAsyncssh().isEmpty() || keygenPath().isEmpty()) {
            QSKIP("needs python with asyncssh and ssh-keygen (see docs/ssh/testing.md)");
        }
        m_logPath = m_dir.filePath("log/securet.log");
        st::log::LoggerOptions lo;
        lo.file = m_logPath.toStdString();
        lo.level = st::log::Level::Trace;
        st::log::logger().start(lo);

        m_ed = generateKey(m_dir.path(), "u_ed25519", "ed25519");
        m_rsa = generateKey(m_dir.path(), "u_rsa", "rsa");
        m_ecdsa = generateKey(m_dir.path(), "u_ecdsa", "ecdsa");
        m_encrypted = generateKey(m_dir.path(), "u_enc", "ed25519", kPassphrase);
        QVERIFY(m_ed && m_rsa && m_ecdsa && m_encrypted);
        QFile auth(m_dir.filePath("authorized_keys"));
        QVERIFY(auth.open(QIODevice::WriteOnly));
        for (const auto* k : {&*m_ed, &*m_rsa, &*m_ecdsa, &*m_encrypted}) {
            auth.write((k->type + " " + k->base64 + " t\n").toUtf8());
        }
        auth.close();
        QVERIFY(m_main.start({"--host-key", m_dir.filePath("hostkey"), "--password", kPassword, "--kbdint", "--authorized-keys",
                              m_dir.filePath("authorized_keys")}));
        m_hostPub = m_dir.filePath("hostkey.pub");
    }

    void cleanupTestCase() {
        m_main.stop();
        st::log::logger().stop();
        // Credentials must never reach the log, at the most verbose level.
        QFile log(m_logPath);
        if (log.open(QIODevice::ReadOnly)) {
            const QByteArray text = log.readAll();
            QVERIFY2(text.size() > 1000, "the log should contain the session lifecycle");
            QVERIFY(!text.contains(kPassword));
            QVERIFY(!text.contains(kPassphrase));
            QVERIFY(!text.contains("PRIVATE KEY"));
            QVERIFY(text.contains("authenticated with"));
        }
    }

    // ------------------------------------------------------------------ connection errors
    void connectionRefused() {
        quint16 port = 0;
        {
            PyServer s;
            QVERIFY(s.start({"--host-key", m_dir.filePath("tmp_hostkey"), "--password", "x"}));
            port = s.port();
        }  // server stopped: nothing listens on the port any more
        SshRig rig(localConfig(port, "tester", {pw()}), newStore());
        rig.transport.open();
        QVERIFY(waitFor([&] { return rig.failed(); }, 10000));
        QCOMPARE(rig.failure->kind, SshErrorKind::ConnectionRefused);
        QVERIFY(!rig.failure->detail.empty());
        QVERIFY(rig.sawState(SshState::Connecting));
        QVERIFY(!rig.sawState(SshState::KeyExchange));
        QCOMPARE(rig.states.back(), SshState::Disconnected);
    }
    void dnsFailure() {
        auto c = localConfig(22, "tester", {pw()});
        c.host = "no-such-host.invalid";
        SshRig rig(c, newStore());
        rig.transport.open();
        QVERIFY(waitFor([&] { return rig.failed(); }, 15000));
        QCOMPARE(rig.failure->kind, SshErrorKind::DnsFailure);
    }
    void connectTimeout() {
        auto c = localConfig(22, "tester", {pw()});
        c.host = "192.0.2.1";
        c.timeouts.connect = std::chrono::milliseconds(1200);
        SshRig rig(c, newStore());
        QElapsedTimer t;
        t.start();
        rig.transport.open();
        QVERIFY(waitFor([&] { return rig.failed(); }, 10000));
        QVERIFY(rig.failure->kind == SshErrorKind::ConnectTimeout || rig.failure->kind == SshErrorKind::NetworkUnreachable);
        QVERIFY(t.elapsed() < 5000);
    }
    void invalidConfigurationFailsWithoutNetwork() {
        auto c = localConfig(22, "tester", {pw()});
        c.host = "bad host name";
        SshRig rig(c, newStore());
        rig.transport.open();
        QVERIFY(rig.failed());
        QCOMPARE(rig.transport.lastError()->kind, SshErrorKind::InvalidConfiguration);
        QVERIFY(!rig.sawState(SshState::Connecting));
    }
    void handshakeTimeoutWhenServerNeverSpeaks() {
        // A listener that accepts but never sends the SSH banner.
        WSADATA d;
        WSAStartup(MAKEWORD(2, 2), &d);
        SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        QVERIFY(bind(ls, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0);
        int len = sizeof a;
        getsockname(ls, reinterpret_cast<sockaddr*>(&a), &len);
        listen(ls, 1);
        auto c = localConfig(ntohs(a.sin_port), "tester", {pw()});
        c.timeouts.handshake = std::chrono::milliseconds(1000);
        SshRig rig(c, newStore());
        rig.transport.open();
        QVERIFY(waitFor([&] { return rig.failed(); }, 10000));
        QCOMPARE(rig.failure->kind, SshErrorKind::HandshakeTimeout);
        closesocket(ls);
    }

    // ------------------------------------------------------------------ host keys
    void unknownHostKeyRequiresConfirmationAndShowsRealFingerprint() {
        auto store = newStore();
        SshRig rig(config({pw()}, HostKeyPolicy::Ask), store);
        rig.transport.setCredentials(SecureString(kPassword), SecureString());
        rig.answers.hostKey = HostKeyDecision::AcceptOnce;
        rig.transport.open();
        QVERIFY(waitFor([&] { return settled(rig); }));
        QVERIFY2(rig.running(), rig.failure ? rig.failure->describe().c_str() : "not running");
        QCOMPARE(rig.answers.hostKeyPrompts, 1);
        const auto& p = rig.answers.lastHostKeyPrompt;
        QCOMPARE(p.status, HostKeyMatch::Unknown);
        QCOMPARE(QString::fromStdString(p.keyType), QString("ssh-ed25519"));
        QCOMPARE(QString::fromStdString(p.sha256), keygenFingerprint(m_hostPub));  // matches ssh-keygen -lf of the server key
        QVERIFY(QString::fromStdString(p.md5).startsWith("MD5:"));
        QVERIFY(rig.sawState(SshState::HostKeyVerification));
        // Accepting once must not persist anything.
        HostKeyRecord r{"127.0.0.1", m_main.port(), p.keyType, readPublicKey(m_hostPub)->base64.toStdString()};
        QCOMPARE(store->lookup(r).match, HostKeyMatch::Unknown);
    }
    void rejectedHostKeyAbortsBeforeAuthentication() {
        SshRig rig(config({pw()}, HostKeyPolicy::Ask), newStore());
        rig.transport.open();  // default answer: Reject
        QVERIFY(waitFor([&] { return rig.failed(); }));
        QCOMPARE(rig.failure->kind, SshErrorKind::HostKeyRejected);
        QCOMPARE(rig.answers.passwordPrompts, 0);  // never got as far as sending credentials
        QVERIFY(!rig.sawState(SshState::Authenticating));
    }
    void acceptAndSaveThenReconnectWithoutPrompt() {
        auto store = newStore();
        {
            SshRig rig(config({pw()}, HostKeyPolicy::Ask), store);
            rig.transport.setCredentials(SecureString(kPassword), SecureString());
            rig.answers.hostKey = HostKeyDecision::AcceptAndSave;
            rig.transport.open();
            QVERIFY(waitFor([&] { return rig.running(); }));
            QCOMPARE(rig.answers.hostKeyPrompts, 1);
        }
        SshRig again(config({pw()}, HostKeyPolicy::Ask), store);
        again.transport.setCredentials(SecureString(kPassword), SecureString());
        again.transport.open();
        QVERIFY(waitFor([&] { return again.running(); }));
        QCOMPARE(again.answers.hostKeyPrompts, 0);  // known host: no prompt
    }
    void changedHostKeyIsRejectedByDefaultWithHardWarning() {
        auto store = newStore();
        auto other = generateKey(m_dir.path(), "other_host", "ed25519");
        QVERIFY(other);
        const HostKeyRecord stale{"127.0.0.1", m_main.port(), "ssh-ed25519", other->base64.toStdString()};
        QVERIFY(store->add(stale));

        SshRig rig(config({pw()}, HostKeyPolicy::Ask), store);
        rig.transport.setCredentials(SecureString(kPassword), SecureString());
        rig.transport.open();  // answer: Reject
        QVERIFY(waitFor([&] { return rig.failed(); }));
        QCOMPARE(rig.failure->kind, SshErrorKind::HostKeyChanged);
        QCOMPARE(rig.answers.lastHostKeyPrompt.status, HostKeyMatch::Changed);
        QCOMPARE(rig.answers.lastHostKeyPrompt.storedFingerprints.size(), std::size_t(1));
        QCOMPARE(QString::fromStdString(rig.answers.lastHostKeyPrompt.storedFingerprints[0]), keygenFingerprint(other->publicPath));
        QVERIFY(rig.failure->message.find("CHANGED") != std::string::npos);
        QCOMPARE(rig.answers.passwordPrompts, 0);
        QCOMPARE(store->lookup(stale).match, HostKeyMatch::Match);  // the stored key was not touched
    }
    void changedHostKeyCannotBeSavedWithPlainAccept() {
        auto store = newStore();
        auto other = generateKey(m_dir.path(), "other_host2", "ed25519");
        const HostKeyRecord stale{"127.0.0.1", m_main.port(), "ssh-ed25519", other->base64.toStdString()};
        QVERIFY(store->add(stale));
        SshRig rig(config({pw()}, HostKeyPolicy::Ask), store);
        rig.answers.hostKey = HostKeyDecision::AcceptAndSave;  // not enough for a changed key
        rig.transport.open();
        QVERIFY(waitFor([&] { return rig.failed(); }));
        QCOMPARE(rig.failure->kind, SshErrorKind::HostKeyChanged);  // a plain "accept" never overrides a stored key
        QCOMPARE(store->lookup(stale).match, HostKeyMatch::Match);
    }
    void changedHostKeyCanBeReplacedOnlyExplicitly() {
        auto store = newStore();
        auto other = generateKey(m_dir.path(), "other_host3", "ed25519");
        const HostKeyRecord stale{"127.0.0.1", m_main.port(), "ssh-ed25519", other->base64.toStdString()};
        QVERIFY(store->add(stale));
        SshRig rig(config({pw()}, HostKeyPolicy::Ask), store);
        rig.transport.setCredentials(SecureString(kPassword), SecureString());
        rig.answers.hostKey = HostKeyDecision::ReplaceAndSave;
        rig.transport.open();
        QVERIFY(waitFor([&] { return rig.running(); }));
        QCOMPARE(store->lookup(stale).match, HostKeyMatch::Changed);  // the old key is gone
        const HostKeyRecord current{"127.0.0.1", m_main.port(), "ssh-ed25519", readPublicKey(m_hostPub)->base64.toStdString()};
        QCOMPARE(store->lookup(current).match, HostKeyMatch::Match);
    }
    void strictPolicyRejectsUnknownWithoutAsking() {
        SshRig rig(config({pw()}, HostKeyPolicy::Strict), newStore());
        rig.transport.open();
        QVERIFY(waitFor([&] { return rig.failed(); }));
        QCOMPARE(rig.failure->kind, SshErrorKind::HostKeyRejected);
        QCOMPARE(rig.answers.hostKeyPrompts, 0);
    }
    void acceptNewPolicySavesUnknownButStillRejectsChanged() {
        auto store = newStore();
        {
            SshRig rig(config({pw()}, HostKeyPolicy::AcceptNew), store);
            rig.transport.setCredentials(SecureString(kPassword), SecureString());
            rig.transport.open();
            QVERIFY(waitFor([&] { return rig.running(); }));
            QCOMPARE(rig.answers.hostKeyPrompts, 0);
        }
        const HostKeyRecord current{"127.0.0.1", m_main.port(), "ssh-ed25519", readPublicKey(m_hostPub)->base64.toStdString()};
        QCOMPARE(store->lookup(current).match, HostKeyMatch::Match);  // trust on first use stored it

        auto store2 = newStore();
        auto other = generateKey(m_dir.path(), "other_host4", "ed25519");
        QVERIFY(store2->add({"127.0.0.1", m_main.port(), "ssh-ed25519", other->base64.toStdString()}));
        SshRig changed(config({pw()}, HostKeyPolicy::AcceptNew), store2);
        changed.transport.open();
        QVERIFY(waitFor([&] { return changed.failed(); }));
        QCOMPARE(changed.failure->kind, SshErrorKind::HostKeyChanged);
        QCOMPARE(changed.answers.hostKeyPrompts, 0);
    }

    // ------------------------------------------------------------------ authentication
    void passwordPromptedAndAccepted() {
        SshRig rig(config({pw()}), newStore());
        rig.answers.password = kPassword;
        rig.transport.open();
        QVERIFY(waitFor([&] { return rig.running(); }));
        QCOMPARE(rig.answers.passwordPrompts, 1);
        QVERIFY(waitFor([&] { return screenContains(rig.term(), "READY"); }));
        for (auto s : {SshState::Connecting, SshState::TransportEstablished, SshState::KeyExchange, SshState::HostKeyVerification,
                       SshState::Authenticating, SshState::Authenticated, SshState::ChannelOpening, SshState::Running}) {
            QVERIFY2(rig.sawState(s), std::string(toString(s)).c_str());
        }
    }
    void presetPasswordIsUsedWithoutPrompt() {
        auto rig = openPasswordSession();
        QVERIFY(rig);
        QCOMPARE(rig->answers.passwordPrompts, 0);
    }
    void wrongPasswordIsRetriedThenFails() {
        SshRig rig(config({pw()}), newStore());
        rig.answers.password = "wrong-password";
        rig.transport.open();
        QVERIFY(waitFor([&] { return rig.failed(); }));
        QCOMPARE(rig.failure->kind, SshErrorKind::AuthenticationFailed);
        QCOMPARE(rig.answers.passwordPrompts, 3);
        QVERIFY(rig.failure->describe().find("wrong-password") == std::string::npos);  // never echoed in errors
    }
    void cancellingThePasswordPromptEndsTheAttempt() {
        SshRig rig(config({pw()}), newStore());
        rig.answers.cancelPassword = true;
        rig.transport.open();
        QVERIFY(waitFor([&] { return rig.failed(); }));
        QCOMPARE(rig.failure->kind, SshErrorKind::AuthCancelled);
    }
    void keyboardInteractiveWithSeveralPrompts() {
        SshRig rig(config({kbd()}), newStore());
        rig.answers.kbdAnswers = {"tester", "123456"};
        rig.transport.open();
        QVERIFY(waitFor([&] { return rig.running(); }));
        QCOMPARE(rig.answers.lastKbdPrompts, (QStringList{"Confirm user name: ", "Verification code: "}));
        QCOMPARE(rig.answers.lastKbdEcho, (QList<bool>{true, false}));  // the UI must hide the code
    }
    void keyboardInteractiveWrongCodeFails() {
        SshRig rig(config({kbd()}), newStore());
        rig.answers.kbdAnswers = {"tester", "000000"};
        rig.transport.open();
        QVERIFY(waitFor([&] { return rig.failed(); }));
        QCOMPARE(rig.failure->kind, SshErrorKind::AuthenticationFailed);
    }
    void publicKeyAuthentication_data() {
        QTest::addColumn<int>("which");
        QTest::newRow("ed25519") << 0;
        QTest::newRow("rsa") << 1;
        QTest::newRow("ecdsa") << 2;
    }
    void publicKeyAuthentication() {
        QFETCH(int, which);
        const KeyPair& k = which == 0 ? *m_ed : which == 1 ? *m_rsa : *m_ecdsa;
        SshRig rig(config({key(k)}), newStore());
        rig.transport.open();
        QVERIFY(waitFor([&] { return settled(rig); }));
        QVERIFY2(rig.running(), rig.failure ? rig.failure->describe().c_str() : "?");
        QCOMPARE(rig.answers.passwordPrompts + rig.answers.passphrasePrompts, 0);
    }
    void encryptedKeyPromptsForPassphrase() {
        SshRig rig(config({key(*m_encrypted)}), newStore());
        rig.answers.passphrase = kPassphrase;
        rig.transport.open();
        QVERIFY(waitFor([&] { return rig.running(); }));
        QCOMPARE(rig.answers.passphrasePrompts, 1);
    }
    void encryptedKeyUsesPresetPassphrase() {
        SshRig rig(config({key(*m_encrypted)}), newStore());
        rig.transport.setCredentials(SecureString(), SecureString(kPassphrase));
        rig.transport.open();
        QVERIFY(waitFor([&] { return rig.running(); }));
        QCOMPARE(rig.answers.passphrasePrompts, 0);
    }
    void wrongPassphraseFailsAfterRetries() {
        SshRig rig(config({key(*m_encrypted)}), newStore());
        rig.answers.passphrase = "not-the-passphrase";
        rig.transport.open();
        QVERIFY(waitFor([&] { return rig.failed(); }));
        QCOMPARE(rig.answers.passphrasePrompts, 3);
        QVERIFY(rig.notices.join("\n").contains("Wrong passphrase"));
        QVERIFY(rig.failure->describe().find("not-the-passphrase") == std::string::npos);
    }
    void cancellingThePassphrasePrompt() {
        SshRig rig(config({key(*m_encrypted)}), newStore());
        rig.answers.cancelPassphrase = true;
        rig.transport.open();
        QVERIFY(waitFor([&] { return rig.failed(); }));
        QCOMPARE(rig.failure->kind, SshErrorKind::AuthCancelled);
    }
    void missingKeyFileFallsThroughToNextMethod() {
        SshRig rig(config({{AuthMethodKind::PublicKey, (m_dir.path() + "/no-such-key").toStdString()}, pw()}), newStore());
        rig.answers.password = kPassword;
        rig.transport.open();
        QVERIFY(waitFor([&] { return rig.running(); }));
        QVERIFY(rig.notices.join("\n").contains("Cannot read the private key"));
    }
    void agentMethodWithoutAgentIsSkipped() {
        SshRig rig(config({{AuthMethodKind::Agent, {}}, pw()}), newStore());
        rig.answers.password = kPassword;
        rig.transport.open();
        QVERIFY(waitFor([&] { return rig.running(); }));
        QCOMPARE(rig.answers.passwordPrompts, 1);
    }
    void methodsNotOfferedByServerGiveNoAuthMethods() {
        PyServer keysOnly;
        QVERIFY(keysOnly.start({"--host-key", m_dir.filePath("hostkey_keysonly"), "--authorized-keys", m_dir.filePath("authorized_keys")}));
        auto keysOnlyConfig = localConfig(keysOnly.port(), "tester", {pw()});
        keysOnlyConfig.hostKeyPolicy = HostKeyPolicy::AcceptNew;
        SshRig rig(keysOnlyConfig, newStore());
        rig.transport.open();
        QVERIFY(waitFor([&] { return rig.failed(); }));
        QCOMPARE(rig.failure->kind, SshErrorKind::NoAuthMethods);
        QVERIFY(rig.failure->detail.find("publickey") != std::string::npos);
    }
    void unknownUserIsRejected() {
        auto c = config({pw()});
        c.username = "intruder";
        SshRig rig(c, newStore());
        rig.answers.password = kPassword;
        rig.transport.open();
        QVERIFY(waitFor([&] { return rig.failed(); }));
        QCOMPARE(rig.failure->kind, SshErrorKind::AuthenticationFailed);
    }
    void walkingAwayFromAPromptCanStillBeDisconnected() {
        SshRig rig(config({pw()}), newStore());
        rig.answers.ignoreAll = true;
        rig.transport.open();
        QVERIFY(waitFor([&] { return rig.answers.passwordPrompts == 1; }));
        QElapsedTimer t;
        t.start();
        rig.transport.close();
        QVERIFY(waitFor([&] { return rig.closed(); }, 5000));
        QVERIFY(rig.transport.waitForStopped(3000));
        QVERIFY(t.elapsed() < 3000);
        QVERIFY(!rig.failure);
    }

    // ------------------------------------------------------------------ terminal channel
    void ptyHasEngineSizeAndTerminalType() {
        auto rig = openPasswordSession(120, 40);
        QVERIFY(rig);
        rig->type("size\r");
        QVERIFY(waitFor([&] { return screenContains(rig->term(), "SIZE 120x40"); }));
        rig->type("term\r");
        QVERIFY(waitFor([&] { return screenContains(rig->term(), "TERM xterm-256color"); }));
    }
    void terminalTypeIsConfigurable() {
        auto c = config({pw()});
        c.terminalType = "vt220";
        SshRig rig(c, newStore());
        rig.transport.setCredentials(SecureString(kPassword), SecureString());
        rig.transport.open();
        QVERIFY(waitFor([&] { return rig.running(); }));
        QVERIFY(waitFor([&] { return screenContains(rig.term(), "READY"); }));
        rig.type("term\r");
        QVERIFY(waitFor([&] { return screenContains(rig.term(), "TERM vt220"); }));
    }
    void inputAndOutputRoundTrip() {
        auto rig = openPasswordSession();
        QVERIFY(rig);
        rig->type("hello world\r");
        QVERIFY(waitFor([&] { return screenContains(rig->term(), "GOT:hello world"); }));
    }
    void unicodeSurvivesTheRoundTrip() {
        auto rig = openPasswordSession();
        QVERIFY(rig);
        const QString text = QString::fromUtf8("\xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7 \xe4\xb8\xad\xe6\x96\x87 \xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e \xed\x95\x9c\xea\xb5\xad\xec\x96\xb4 \xf0\x9f\x98\x80");
        rig->type(text + "\r");
        QVERIFY(waitFor([&] { return screenContains(rig->term(), "GOT:" + text.toStdString()); }));
    }
    void resizeReachesTheServerAndIsCoalesced() {
        auto rig = openPasswordSession(100, 30);
        QVERIFY(rig);
        const int before = rig->transport.resizeCallCount();
        for (int i = 0; i < 80; ++i) {
            rig->session.resize(60 + i, 20 + i % 15);  // a window drag: many events, no event loop in between
        }
        rig->session.resize(132, 43);
        QVERIFY(waitFor([&] { return screenContains(rig->term(), "RESIZE 132x43"); }));
        QVERIFY2(rig->transport.resizeCallCount() - before <= 4, "resize requests must be coalesced");
        rig->type("size\r");
        QVERIFY(waitFor([&] { return screenContains(rig->term(), "SIZE 132x43"); }));
    }
    void resizeBeforeConnectedBecomesThePtySize() {
        SshRig rig(config({pw()}), newStore(), 100, 30);
        rig.transport.setCredentials(SecureString(kPassword), SecureString());
        rig.session.resize(90, 33);  // before open(): remembered
        rig.transport.open();
        QVERIFY(waitFor([&] { return rig.running(); }));
        QVERIFY(waitFor([&] { return screenContains(rig.term(), "READY"); }));
        rig.type("size\r");
        QVERIFY(waitFor([&] { return screenContains(rig.term(), "SIZE 90x33"); }));
    }
    void ctrlCReachesTheRemoteSide() {
        auto rig = openPasswordSession();
        QVERIFY(rig);
        rig->type("partial");
        rig->session.sendBytes(QByteArray(1, '\x03'));  // what the keyboard layer sends for Ctrl+C
        QVERIFY(waitFor([&] { return screenContains(rig->term(), "^C"); }));
    }
    void remoteExitEndsCleanlyWithStatus() {
        auto rig = openPasswordSession();
        QVERIFY(rig);
        rig->type("exit 3\r");
        QVERIFY(waitFor([&] { return rig->closed(); }));
        QVERIFY(rig->disconnectedSignal);
        QCOMPARE(rig->exitStatus, 3);
        QVERIFY(!rig->failure);
        QVERIFY(rig->transport.waitForStopped(2000));
        QCOMPARE(rig->states.back(), SshState::Disconnected);
    }
    void networkLossIsReportedAsAFailure() {
        auto rig = openPasswordSession();
        QVERIFY(rig);
        rig->type("drop\r");
        QVERIFY(waitFor([&] { return rig->failed(); }, 10000));
        QVERIFY2(rig->failure->kind == SshErrorKind::ConnectionLost || rig->failure->kind == SshErrorKind::ConnectionReset ||
                     rig->failure->kind == SshErrorKind::ServerDisconnected,
                 std::string(toString(rig->failure->kind)).c_str());
        QVERIFY(rig->transport.waitForStopped(2000));
    }
    void localDisconnectIsPrompt() {
        auto rig = openPasswordSession();
        QVERIFY(rig);
        QElapsedTimer t;
        t.start();
        rig->transport.close();
        QVERIFY(waitFor([&] { return rig->closed(); }, 5000));
        QVERIFY(rig->transport.waitForStopped(3000));
        QVERIFY(t.elapsed() < 2000);
        QVERIFY(!rig->failure);
        QVERIFY(rig->disconnectedSignal);
        rig->type("ignored\r");  // writing to a closed transport is harmless
    }
    void reconnectAfterDisconnectUsesAFreshSession() {
        auto rig = openPasswordSession();
        QVERIFY(rig);
        rig->transport.close();
        QVERIFY(waitFor([&] { return rig->closed(); }));
        rig->session.terminal().resize(100, 30);
        rig->transport.setCredentials(SecureString(kPassword), SecureString());
        rig->transport.open();
        QVERIFY(waitFor([&] { return rig->running(); }));
        rig->type("again\r");
        QVERIFY(waitFor([&] { return screenContains(rig->term(), "GOT:again"); }));
    }
    void destroyingTheTransportWhileRunningDoesNotHang() {
        auto rig = openPasswordSession();
        QVERIFY(rig);
        rig->type("flood 100000\r");
        QTest::qWait(100);
        QElapsedTimer t;
        t.start();
        rig.reset();  // output is flowing, the worker is busy
        QVERIFY2(t.elapsed() < 3000, "destruction must not hang");
    }
    // Phase 12 (found by the soak test): closing a running SSH connection leaked its socket. libssh's ssh_disconnect()
    // never closes a socket handed over with SSH_OPTIONS_FD and then forgets it, so ssh_free() did not close it either.
    void closingConnectionsDoesNotLeakSockets() {
        const auto handles = [] {
            DWORD n = 0;
            GetProcessHandleCount(GetCurrentProcess(), &n);
            return static_cast<int>(n);
        };
        {
            auto warm = openPasswordSession();  // first use: Winsock, libssh and thread-pool handles that stay
            QVERIFY(warm);
        }
        QTest::qWait(300);
        const int before = handles();
        constexpr int kCycles = 30;
        for (int i = 0; i < kCycles; ++i) {
            auto rig = openPasswordSession();
            QVERIFY(rig);
            rig.reset();  // the user closes the pane: a polite disconnect of a running session
        }
        QTest::qWait(500);
        const int after = handles();
        qInfo("%d connections opened and closed: %d handles before, %d after", kCycles, before, after);
        QVERIFY2(after - before < 10, qPrintable(QStringLiteral("%1 handles more after %2 connections").arg(after - before).arg(kCycles)));
        QCOMPARE(SshConnection::doubleCloseCount(), 0);  // Phase 13: libssh 0.11.1 never closed one of them itself
    }

    // Phase 13 (rc2 review 2.3): SshConnection::disconnect closes the socket itself because libssh 0.11.1 does not.
    // This checks the library directly: after ssh_disconnect() and ssh_free() a socket handed over with SSH_OPTIONS_FD
    // must still be open. If a future libssh closes it, this fails: then the workaround must go (closing it a second
    // time could close a handle that was meanwhile reused for another socket). See docs/decisions.md.
    void libsshLeavesAHandedOverSocketOpen() {
        SOCKET s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        QVERIFY(s != INVALID_SOCKET);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_port = htons(m_main.port());
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        QVERIFY(::connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0);
        ssh_session session = ssh_new();
        QVERIFY(session != nullptr);
        unsigned int port = m_main.port();
        socket_t fd = s;
        ssh_options_set(session, SSH_OPTIONS_HOST, "127.0.0.1");
        ssh_options_set(session, SSH_OPTIONS_PORT, &port);
        ssh_options_set(session, SSH_OPTIONS_USER, "tester");
        ssh_options_set(session, SSH_OPTIONS_FD, &fd);
        const int connected = ssh_connect(session);
        const auto isOpen = [s] {
            int type = 0;
            int len = sizeof type;
            return ::getsockopt(s, SOL_SOCKET, SO_TYPE, reinterpret_cast<char*>(&type), &len) == 0;
        };
        const bool afterConnect = isOpen();
        ssh_disconnect(session);
        const bool afterDisconnect = isOpen();
        ssh_free(session);
        const bool afterFree = isOpen();
        if (afterFree) ::closesocket(s);
        qInfo("libssh %s: socket open after connect %d, after ssh_disconnect %d, after ssh_free %d", ssh_version(0), afterConnect,
              afterDisconnect, afterFree);
        QCOMPARE(connected, SSH_OK);
        QVERIFY(afterConnect);
        QVERIFY2(afterDisconnect && afterFree,
                 "libssh now closes a socket handed over with SSH_OPTIONS_FD: remove the close in SshConnection::disconnect");
    }

    void destroyingDuringConnectDoesNotHang() {
        auto c = localConfig(22, "tester", {pw()});
        c.host = "192.0.2.1";
        c.timeouts.connect = std::chrono::milliseconds(30000);
        auto rig = std::make_unique<SshRig>(c, newStore());
        rig->transport.open();
        QTest::qWait(200);
        QElapsedTimer t;
        t.start();
        rig.reset();
        QVERIFY2(t.elapsed() < 3000, "destruction must interrupt the connect");
    }

    // ------------------------------------------------------------------ flow control
    void largeOutputIsBoundedAndKeepsTheUiResponsive() {
        auto rig = openPasswordSession(120, 40);
        QVERIFY(rig);
        PROCESS_MEMORY_COUNTERS before{};
        GetProcessMemoryInfo(GetCurrentProcess(), &before, sizeof before);
        rig->type("flood 300000\r");
        QElapsedTimer timer;
        timer.start();
        // Responsiveness is what a 1 ms timer sees (Phase 12): on the Windows platform one processEvents() call keeps
        // delivering queued work and returned only after 1.5 s, while timers kept firing every 13-15 ms (bench_macros,
        // windows platform). The return gap is still reported.
        QElapsedTimer probeClock;
        probeClock.start();
        qint64 timerGap = 0, lastTick = 0;
        QTimer probe;
        probe.setTimerType(Qt::PreciseTimer);
        probe.setInterval(1);
        QObject::connect(&probe, &QTimer::timeout, [&] {
            const qint64 now = probeClock.elapsed();
            timerGap = std::max(timerGap, now - lastTick);
            lastTick = now;
        });
        probe.start();
        qint64 maxGap = 0, last = 0, maxPending = 0;
        while (!screenContains(rig->term(), "FLOOD-DONE") && timer.elapsed() < 180000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            maxPending = std::max<qint64>(maxPending, rig->session.pendingBytes());
            const qint64 now = timer.elapsed();
            maxGap = std::max(maxGap, now - last);
            last = now;
        }
        probe.stop();
        QVERIFY2(screenContains(rig->term(), "FLOOD-DONE"), "the output never completed");
        PROCESS_MEMORY_COUNTERS after{};
        GetProcessMemoryInfo(GetCurrentProcess(), &after, sizeof after);
        qInfo() << "300k lines over SSH:" << timer.elapsed() << "ms, received" << rig->transport.bytesReceived() / 1024 << "KB, max parse backlog"
                << maxPending / 1024 << "KB, worst timer gap" << timerGap << "ms (processEvents returned after at most" << maxGap << "ms), history" << rig->term().scrollbackSize()
                << "lines, working set +" << (static_cast<qint64>(after.WorkingSetSize) - static_cast<qint64>(before.WorkingSetSize)) / (1024 * 1024) << "MB";
        QVERIFY2(maxPending < 16 * 1024 * 1024, "the parse backlog was not bounded");
#ifdef __SANITIZE_ADDRESS__
        constexpr int kMaxStallMs = 5000;
#else
        constexpr int kMaxStallMs = 1000;
#endif
        QVERIFY2(timerGap < kMaxStallMs, "the event loop stalled");
        QVERIFY(rig->term().scrollbackSize() >= 190000);
        rig->type("size\r");  // still interactive afterwards
        QVERIFY(waitFor([&] { return screenContains(rig->term(), "SIZE 120x40"); }));
    }
    void slowTerminalThrottlesTheRemoteInsteadOfBuffering() {
        auto rig = openPasswordSession();
        QVERIFY(rig);
        QElapsedTimer transferTimer;
        rig->transport.setOutputPaused(true);  // the engine is "behind"
        rig->type("bytes 40000000\r");         // 40 MB the server wants to send
        QTest::qWait(2500);
        // With delivery paused only a bounded amount may have been pulled off the connection:
        // the 1 MB staging buffer plus whatever the SSH window and socket buffers hold.
        QVERIFY2(rig->transport.bytesReceived() < 12ull * 1024 * 1024, QByteArray::number(qulonglong(rig->transport.bytesReceived())).constData());
        QElapsedTimer resumed;
        resumed.start();
        rig->transport.setOutputPaused(false);
#ifdef __SANITIZE_ADDRESS__
        constexpr int kTransferMs = 900000;  // ASan slows parsing several-fold
#else
        constexpr int kTransferMs = 120000;
#endif
        QVERIFY(waitFor([&] { return screenContains(rig->term(), "BYTES-DONE"); }, kTransferMs));
        QVERIFY(rig->transport.bytesReceived() >= 40ull * 1000 * 1000);
        qInfo() << "40 MB over SSH after resume:" << resumed.elapsed() << "ms (" << 40000.0 / std::max<qint64>(1, resumed.elapsed()) << "MB/s, parser+terminal+SSH)";
    }

    // ------------------------------------------------------------------ diagnostics
    void rawRecordingIsOffByDefaultAndCapturesOutputOnly() {
        const QString file = m_dir.filePath("recording.bin");
        QFile::remove(file);
        {
            auto rig = openPasswordSession();
            QVERIFY(rig);
            QVERIFY(!QFile::exists(file));
        }
        auto c = config({pw()});
        c.recordOutputPath = file.toStdString();
        SshRig rig(c, newStore());
        rig.transport.setCredentials(SecureString(kPassword), SecureString());
        rig.transport.open();
        QVERIFY(waitFor([&] { return rig.running(); }));
        QVERIFY(waitFor([&] { return screenContains(rig.term(), "READY"); }));
        rig.transport.close();
        QVERIFY(waitFor([&] { return rig.closed(); }));
        QVERIFY(rig.transport.waitForStopped(3000));
        QFile f(file);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray recorded = f.readAll();
        QVERIFY(recorded.contains("READY"));
        QVERIFY(!recorded.contains(kPassword));
    }
};

QTEST_MAIN(TestSshIntegration)
#include "test_ssh_integration.moc"
