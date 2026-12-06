#include <QtTest>

#include "security/SecureString.h"
#include "ssh/SshConfig.h"
#include "ssh/SshTypes.h"
#include "ssh/SshUri.h"

using namespace st::ssh;

namespace {
SshUri parseOk(const char* text) {
    auto r = parseSshUri(text);
    if (auto* e = std::get_if<SshUriError>(&r)) {
        qWarning() << text << "->" << e->message.c_str();
        return {};
    }
    return std::get<SshUri>(r);
}
bool parseFails(const char* text) { return std::holds_alternative<SshUriError>(parseSshUri(text)); }
SshSessionConfig goodConfig() {
    SshSessionConfig c;
    c.host = "example.com";
    c.username = "alice";
    c.authMethods = {{AuthMethodKind::Password, {}}};
    return c;
}
}  // namespace

class TestSshConfig : public QObject {
    Q_OBJECT
private slots:
    void uriHostOnly() {
        const auto u = parseOk("ssh://example.com");
        QCOMPARE(QString::fromStdString(u.host), QString("example.com"));
        QCOMPARE(u.port, std::uint16_t(22));
        QVERIFY(!u.username);
    }
    void uriUserHostPort() {
        const auto u = parseOk("ssh://alice@example.com:2222");
        QCOMPARE(QString::fromStdString(u.host), QString("example.com"));
        QCOMPARE(u.port, std::uint16_t(2222));
        QCOMPARE(QString::fromStdString(*u.username), QString("alice"));
    }
    void uriSchemeIsCaseInsensitiveAndTrailingSlashOk() {
        QCOMPARE(QString::fromStdString(parseOk("SSH://bob@h.example/").host), QString("h.example"));
    }
    void uriIpv4() {
        const auto u = parseOk("ssh://root@192.168.1.10:22");
        QCOMPARE(QString::fromStdString(u.host), QString("192.168.1.10"));
        QCOMPARE(u.port, std::uint16_t(22));
    }
    void uriIpv6() {
        auto u = parseOk("ssh://user@[2001:db8::1]:2200");
        QCOMPARE(QString::fromStdString(u.host), QString("2001:db8::1"));
        QCOMPARE(u.port, std::uint16_t(2200));
        u = parseOk("ssh://[::1]");
        QCOMPARE(QString::fromStdString(u.host), QString("::1"));
        QCOMPARE(u.port, std::uint16_t(22));
        QVERIFY(parseFails("ssh://::1"));               // must be bracketed
        QVERIFY(parseFails("ssh://[::1"));              // unterminated
        QVERIFY(parseFails("ssh://[example.com]:22"));  // brackets only for IPv6
        QVERIFY(parseFails("ssh://[::1]x"));
    }
    void uriPercentEncodedUser() {
        QCOMPARE(QString::fromStdString(*parseOk("ssh://al%40ice@h").username), QString("al@ice"));
        QVERIFY(parseFails("ssh://al%zz@h"));
        QVERIFY(parseFails("ssh://al%4@h"));
        QVERIFY(parseFails("ssh://al%00@h"));  // NUL
        QVERIFY(parseFails("ssh://al%0a@h"));  // control character
    }
    void uriInvalid() {
        QVERIFY(parseFails(""));
        QVERIFY(parseFails("http://example.com"));
        QVERIFY(parseFails("ssh://"));
        QVERIFY(parseFails("ssh://@host"));
        QVERIFY(parseFails("ssh://user@"));
        QVERIFY(parseFails("ssh://bad host"));
        QVERIFY(parseFails("ssh://-oProxyCommand=calc"));
        QVERIFY(parseFails("ssh://host/path"));
        QVERIFY(parseFails("ssh://host?cmd=ls"));
        QVERIFY(parseFails("ssh://host#frag"));
        QVERIFY(parseFails("ssh://host/;rm -rf /"));
        QVERIFY(parseFails("ssh://user:secret@host"));  // passwords are not accepted in URIs
        QVERIFY(parseFails("ssh://host;calc"));
        QVERIFY(parseFails("ssh://host\\share"));
        QVERIFY(parseFails("ssh://.host"));
        QVERIFY(parseFails("ssh://ho..st"));
    }
    void uriInvalidPort() {
        QVERIFY(parseFails("ssh://host:0"));
        QVERIFY(parseFails("ssh://host:65536"));
        QVERIFY(parseFails("ssh://host:-1"));
        QVERIFY(parseFails("ssh://host:abc"));
        QVERIFY(parseFails("ssh://host:"));
        QVERIFY(parseFails("ssh://host:22x"));
        QVERIFY(parseFails("ssh://host:999999999999"));
        QCOMPARE(parseOk("ssh://host:65535").port, std::uint16_t(65535));
        QCOMPARE(parseOk("ssh://host:1").port, std::uint16_t(1));
    }

    void configDefaultsAreValid() {
        const auto c = goodConfig();
        QVERIFY(!validate(c));
        QCOMPARE(c.port, std::uint16_t(22));
        QCOMPARE(QString::fromStdString(c.terminalType), QString("xterm-256color"));
        QCOMPARE(c.hostKeyPolicy, HostKeyPolicy::Ask);
        QVERIFY(c.keepalive.enabled);
    }
    void configRejectsBadFields() {
        auto c = goodConfig();
        c.host = "";
        QVERIFY(validate(c));
        c = goodConfig();
        c.host = "bad host";
        QVERIFY(validate(c));
        c = goodConfig();
        c.host = "-oProxyCommand=x";
        QVERIFY(validate(c));
        c = goodConfig();
        c.host = std::string(300, 'a');
        QVERIFY(validate(c));
        c = goodConfig();
        c.port = 0;
        QVERIFY(validate(c));
        c = goodConfig();
        c.username = "";
        QVERIFY(validate(c));
        c = goodConfig();
        c.username = "a\nb";
        QVERIFY(validate(c));
        c = goodConfig();
        c.username = "-x";
        QVERIFY(validate(c));
        c = goodConfig();
        c.authMethods.clear();
        QVERIFY(validate(c));
        c = goodConfig();
        c.authMethods = {{AuthMethodKind::PublicKey, ""}};
        QVERIFY(validate(c));
        c = goodConfig();
        c.authMethods = {{AuthMethodKind::PublicKey, std::string("a\0b", 3)}};
        QVERIFY(validate(c));
        c = goodConfig();
        c.terminalType = "xterm; rm";
        QVERIFY(validate(c));
        c = goodConfig();
        c.columns = 0;
        QVERIFY(validate(c));
        c = goodConfig();
        c.keepalive.countMax = 0;
        QVERIFY(validate(c));
    }
    void configAcceptsGoodVariants() {
        auto c = goodConfig();
        c.host = "2001:db8::1";
        QVERIFY(!validate(c));
        c.host = "fe80::1%eth0";
        QVERIFY(!validate(c));
        c.host = "192.168.0.1";
        c.authMethods = {{AuthMethodKind::PublicKey, "C:/Users/me/.ssh/id_ed25519"}, {AuthMethodKind::Agent, {}}};
        c.terminalType = "vt220";
        QVERIFY(!validate(c));
        QVERIFY(isValidHostName("my_host.example-1.com"));
        QVERIFY(!isValidHostName("host."));
        QVERIFY(!isValidHostName("hôst"));
    }
    void displayNames() {
        auto c = goodConfig();
        QCOMPARE(QString::fromStdString(displayName(c)), QString("alice@example.com"));
        c.port = 2222;
        QCOMPARE(QString::fromStdString(displayName(c)), QString("alice@example.com:2222"));
        c.host = "::1";
        QCOMPARE(QString::fromStdString(displayName(c)), QString("alice@[::1]:2222"));
    }

    void stateMachineHappyPath() {
        const SshState path[] = {SshState::Disconnected,         SshState::Connecting,     SshState::TransportEstablished,
                                 SshState::KeyExchange,          SshState::HostKeyVerification, SshState::Authenticating,
                                 SshState::Authenticated,        SshState::ChannelOpening, SshState::Running,
                                 SshState::Closing,              SshState::Disconnected};
        for (std::size_t i = 0; i + 1 < std::size(path); ++i) {
            QVERIFY2(canTransition(path[i], path[i + 1]), std::string(toString(path[i])).c_str());
        }
    }
    void stateMachineEveryActiveStateCanClose() {
        for (auto s : {SshState::Connecting, SshState::TransportEstablished, SshState::KeyExchange, SshState::HostKeyVerification,
                       SshState::Authenticating, SshState::Authenticated, SshState::ChannelOpening, SshState::Running}) {
            QVERIFY(canTransition(s, SshState::Closing));
        }
        QVERIFY(!canTransition(SshState::Disconnected, SshState::Closing));
        QVERIFY(!canTransition(SshState::Closing, SshState::Closing));
        QVERIFY(canTransition(SshState::Closing, SshState::Disconnected));
    }
    void stateMachineRejectsSkippingAndBackwards() {
        QVERIFY(!canTransition(SshState::Connecting, SshState::Authenticating));
        QVERIFY(!canTransition(SshState::KeyExchange, SshState::Authenticated));  // no auth without host-key verification
        QVERIFY(!canTransition(SshState::HostKeyVerification, SshState::Running));
        QVERIFY(!canTransition(SshState::Running, SshState::Authenticating));
        QVERIFY(!canTransition(SshState::Closing, SshState::Running));
        QVERIFY(!canTransition(SshState::Disconnected, SshState::Running));
        QVERIFY(!canTransition(SshState::Running, SshState::Disconnected));  // must pass through Closing
    }

    void errorDescriptionIncludesDetail() {
        SshError e{SshErrorKind::ConnectionRefused, "Connection refused", "Winsock 10061"};
        QVERIFY(e);
        QCOMPARE(QString::fromStdString(e.describe()), QString("Connection refused (Winsock 10061)"));
        QVERIFY(!SshError{});
    }

    void secureStringWipesAndIsMoveOnly() {
        static_assert(!std::is_copy_constructible_v<st::security::SecureString>);
        static_assert(!std::is_copy_assignable_v<st::security::SecureString>);
        st::security::SecureString a("hunter2");
        QCOMPARE(a.size(), std::size_t(7));
        st::security::SecureString b(std::move(a));
        QVERIFY(a.empty());  // NOLINT(bugprone-use-after-move): moved-from is defined as empty
        QCOMPARE(QString::fromUtf8(b.c_str()), QString("hunter2"));
        b.clear();
        QVERIFY(b.empty());
        QCOMPARE(QString::fromUtf8(st::security::SecureString::description()), QString("<secret>"));
    }
    void secureZeroOverwrites() {
        char buf[16];
        std::memset(buf, 'x', sizeof buf);
        st::security::secureZero(buf, sizeof buf);
        for (char c : buf) {
            QCOMPARE(c, '\0');
        }
    }
};

QTEST_APPLESS_MAIN(TestSshConfig)
#include "test_sshconfig.moc"
