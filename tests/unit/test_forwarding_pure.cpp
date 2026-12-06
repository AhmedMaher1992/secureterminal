#include <QtTest>

#include "forwarding/ForwardTypes.h"
#include "forwarding/Socks5.h"
#include "ssh/SshConfig.h"

using namespace st::forwarding;

class ForwardingPureTest : public QObject {
    Q_OBJECT

    static ForwardRule local() {
        ForwardRule r;
        r.kind = ForwardKind::Local;
        r.bindPort = 8080;
        r.destHost = "db.internal";
        r.destPort = 5432;
        return r;
    }

private slots:
    // ---------------------------------------------------------------- rules
    void defaultsBindToLoopbackOnly() {
        ForwardRule r;
        QCOMPARE(r.bindAddress, std::string("127.0.0.1"));
        QVERIFY(!r.allowExternalBind);
        QVERIFY(!validate(local()));
    }
    void exposingAPortNeedsExplicitOptIn() {
        auto r = local();
        r.bindAddress = "0.0.0.0";
        QVERIFY(validate(r));
        r.allowExternalBind = true;
        QVERIFY(!validate(r));
        r.bindAddress = "::";
        r.allowExternalBind = false;
        QVERIFY(validate(r));
        r.bindAddress = "192.168.1.5";
        QVERIFY(validate(r));
        r.bindAddress = "::1";
        QVERIFY(!validate(r));
        r.bindAddress = "127.0.0.2";
        QVERIFY(!validate(r));
    }
    void bindAddressMustBeAnIpLiteral() {
        auto r = local();
        for (const char* bad : {"example.com", "", "999.1.1.1", "1.2.3", "[::1]", "127.0.0.1 ", "::1::2", "-1"}) {
            r.bindAddress = bad;
            QVERIFY2(validate(r), bad);
        }
        for (const char* good : {"127.0.0.1", "::1", "2001:db8::1", "0.0.0.0"}) {
            r.bindAddress = good;
            r.allowExternalBind = true;
            QVERIFY2(!validate(r), good);
        }
    }
    void destinationIsValidatedAndDynamicHasNone() {
        auto r = local();
        r.destHost = "";
        QVERIFY(validate(r));
        r.destHost = "bad host";
        QVERIFY(validate(r));
        r.destHost = "::1";
        QVERIFY(!validate(r));
        r.destHost = "db";
        r.destPort = 0;
        QVERIFY(validate(r));
        ForwardRule d;
        d.kind = ForwardKind::Dynamic;
        QVERIFY(!validate(d));
        d.destHost = "x";
        QVERIFY(validate(d));
    }
    void remoteRulesAcceptServerSideBindKeywords() {
        ForwardRule r;
        r.kind = ForwardKind::Remote;
        r.destHost = "localhost";
        r.destPort = 80;
        r.bindPort = 9000;
        for (const char* ok : {"", "localhost", "127.0.0.1"}) {
            r.bindAddress = ok;
            QVERIFY2(!validate(r), ok);
        }
        r.bindAddress = "*";  // GatewayPorts-style exposure on the server
        QVERIFY(validate(r));
        r.allowExternalBind = true;
        QVERIFY(!validate(r));
    }
    void describeIsReadable() {
        QCOMPARE(QString::fromStdString(describe(local())), QStringLiteral("127.0.0.1:8080 -> db.internal:5432"));
        ForwardRule d;
        d.kind = ForwardKind::Dynamic;
        d.bindPort = 1080;
        QCOMPARE(QString::fromStdString(describe(d)), QStringLiteral("SOCKS5 127.0.0.1:1080"));
        auto v6 = local();
        v6.bindAddress = "::1";
        QCOMPARE(QString::fromStdString(describe(v6)), QStringLiteral("[::1]:8080 -> db.internal:5432"));
    }
    void kindsRoundTripThroughText() {
        for (auto k : {ForwardKind::Local, ForwardKind::Remote, ForwardKind::Dynamic}) {
            QCOMPARE(forwardKindFromString(toString(k)).value(), k);
        }
        QVERIFY(!forwardKindFromString("bogus"));
    }

    // ---------------------------------------------------------------- state machine
    void stateMachineAllowsOnlyTheDocumentedTransitions() {
        using S = ForwardState;
        const std::vector<std::pair<S, S>> allowed = {
            {S::Disabled, S::Starting}, {S::Starting, S::Active}, {S::Starting, S::Failed}, {S::Starting, S::Stopping},
            {S::Active, S::Stopping},   {S::Active, S::Failed},   {S::Stopping, S::Stopped}, {S::Stopping, S::Failed},
            {S::Stopped, S::Starting},  {S::Failed, S::Starting}, {S::Stopped, S::Disabled}, {S::Failed, S::Disabled}};
        const S all[] = {S::Disabled, S::Starting, S::Active, S::Stopping, S::Stopped, S::Failed};
        for (S from : all) {
            for (S to : all) {
                const bool expected = std::find(allowed.begin(), allowed.end(), std::make_pair(from, to)) != allowed.end();
                QVERIFY2(canTransition(from, to) == expected, qPrintable(QString("%1 -> %2").arg(toString(from), toString(to))));
            }
        }
    }

    void limitsAreSane() {
        ForwardLimits l;
        QVERIFY(l.valid());
        QCOMPARE(l.maxSocksConnections, 128u);
        l.bufferPerDirection = 10;
        QVERIFY(!l.valid());
        l = {};
        l.maxTotalBufferedBytes = l.bufferPerDirection;
        QVERIFY(!l.valid());
    }

    // ---------------------------------------------------------------- SOCKS5
    static std::string bytes(std::initializer_list<int> v) {
        std::string s;
        for (int b : v) s.push_back(static_cast<char>(b));
        return s;
    }
    void socksIpv4Connect() {
        Socks5Parser p;
        QCOMPARE(p.feed(bytes({5, 1, 0})), Socks5Parser::Status::Send);
        QCOMPARE(p.takeOutput(), bytes({5, 0}));
        QCOMPARE(p.feed(bytes({5, 1, 0, 1, 10, 1, 2, 3, 0x1F, 0x90})), Socks5Parser::Status::Connect);
        QCOMPARE(QString::fromStdString(p.request().host), QStringLiteral("10.1.2.3"));
        QCOMPARE(p.request().port, std::uint16_t(8080));
        QVERIFY(!p.request().isDomain);
    }
    void socksIpv6Connect() {
        Socks5Parser p;
        QCOMPARE(p.feed(bytes({5, 1, 0})), Socks5Parser::Status::Send);
        std::string r = bytes({5, 1, 0, 4, 0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0x01, 0xBB});
        QCOMPARE(p.feed(r), Socks5Parser::Status::Connect);
        QCOMPARE(QString::fromStdString(p.request().host), QStringLiteral("2001:db8:0:0:0:0:0:1"));
        QCOMPARE(p.request().port, std::uint16_t(443));
    }
    void socksDomainConnect() {
        Socks5Parser p;
        (void)p.feed(bytes({5, 1, 0}));
        std::string r = bytes({5, 1, 0, 3, 11}) + "example.com" + bytes({0, 80});
        QCOMPARE(p.feed(r), Socks5Parser::Status::Connect);
        QCOMPARE(QString::fromStdString(p.request().host), QStringLiteral("example.com"));
        QVERIFY(p.request().isDomain);
        QCOMPARE(p.request().port, std::uint16_t(80));
    }
    void socksWorksOneByteAtATimeAndKeepsPipelinedData() {
        const std::string all = bytes({5, 2, 2, 0}) + bytes({5, 1, 0, 3, 3}) + "abc" + bytes({0, 25}) + "HELLO";
        Socks5Parser p;
        Socks5Parser::Status s = Socks5Parser::Status::NeedMore;
        std::size_t i = 0;
        for (; i < all.size(); ++i) {
            s = p.feed(std::string_view(&all[i], 1));
            if (s == Socks5Parser::Status::Connect) {
                ++i;
                break;
            }
            QVERIFY(s != Socks5Parser::Status::Failed);
        }
        QCOMPARE(s, Socks5Parser::Status::Connect);
        QCOMPARE(QString::fromStdString(p.request().host), QStringLiteral("abc"));
        QCOMPARE(QString::fromStdString(p.takeOutput()), QString::fromStdString(bytes({5, 0})));
        // bytes the client sent after the request, in the same read
        Socks5Parser q;
        QCOMPARE(q.feed(all), Socks5Parser::Status::Connect);
        QCOMPARE(QString::fromStdString(q.takeRemainder()), QStringLiteral("HELLO"));
    }
    void socksRefusesUnsupportedCommandsWithProperReplyCodes() {
        for (int cmd : {2 /*BIND*/, 3 /*UDP ASSOCIATE*/}) {
            Socks5Parser p;
            (void)p.feed(bytes({5, 1, 0}));
            (void)p.takeOutput();
            QCOMPARE(p.feed(bytes({5, cmd, 0, 1, 1, 2, 3, 4, 0, 80})), Socks5Parser::Status::Failed);
            const std::string out = p.takeOutput();
            QCOMPARE(out.size(), std::size_t(10));
            QCOMPARE(int(static_cast<unsigned char>(out[1])), 7);  // command not supported
        }
        Socks5Parser p;
        (void)p.feed(bytes({5, 1, 0}));
        (void)p.takeOutput();
        QCOMPARE(p.feed(bytes({5, 1, 0, 9, 1})), Socks5Parser::Status::Failed);
        QCOMPARE(int(static_cast<unsigned char>(p.takeOutput()[1])), 8);  // address type not supported
    }
    void socksRejectsSocks4AuthOnlyClientsAndGarbage() {
        Socks5Parser a;
        QCOMPARE(a.feed(bytes({4, 1, 0, 80, 1, 2, 3, 4, 0})), Socks5Parser::Status::Failed);
        QVERIFY(a.error().find("SOCKS4") != std::string::npos);
        Socks5Parser b;  // only username/password offered
        QCOMPARE(b.feed(bytes({5, 1, 2})), Socks5Parser::Status::Failed);
        QCOMPARE(b.takeOutput(), bytes({5, 0xFF}));
        Socks5Parser c;
        QCOMPARE(c.feed("GET / HTTP/1.1\r\n"), Socks5Parser::Status::Failed);
        Socks5Parser d;
        (void)d.feed(bytes({5, 1, 0}));
        QCOMPARE(d.feed(bytes({5, 1, 0, 3, 0})), Socks5Parser::Status::Failed);  // empty domain
        Socks5Parser e;
        (void)e.feed(bytes({5, 1, 0}));
        QCOMPARE(e.feed(bytes({5, 1, 0, 1, 1, 2, 3, 4, 0, 0})), Socks5Parser::Status::Failed);  // port 0
    }
    void socksHandshakeIsBounded() {
        Socks5Parser p;
        (void)p.feed(bytes({5, 1, 0}));
        const std::string junk(Socks5Parser::kMaxHandshakeBytes + 10, 'x');
        Socks5Parser q;
        QCOMPARE(q.feed(bytes({5, 255}) + std::string(255, '\x09') + junk), Socks5Parser::Status::Failed);
    }
    void socksReplyIsTenBytes() {
        const std::string r = Socks5Parser::reply(Socks5Parser::Reply::ConnectionRefused);
        QCOMPARE(r.size(), std::size_t(10));
        QCOMPARE(int(static_cast<unsigned char>(r[0])), 5);
        QCOMPARE(int(static_cast<unsigned char>(r[1])), 5);
    }

    // ---------------------------------------------------------------- ProxyJump
    void proxyJumpParsing() {
        std::vector<st::ssh::JumpHop> hops;
        QVERIFY(!st::ssh::parseProxyJump("alice@jump1.example.com:2222,bob@jump2", hops));
        QCOMPARE(hops.size(), std::size_t(2));
        QCOMPARE(QString::fromStdString(hops[0].username), QStringLiteral("alice"));
        QCOMPARE(hops[0].port, std::uint16_t(2222));
        QCOMPARE(QString::fromStdString(hops[1].host), QStringLiteral("jump2"));
        QCOMPARE(hops[1].port, std::uint16_t(22));
        QCOMPARE(QString::fromStdString(st::ssh::toProxyJump(hops)), QStringLiteral("alice@jump1.example.com:2222,bob@jump2"));
    }
    void proxyJumpIpv6UriAndNone() {
        std::vector<st::ssh::JumpHop> hops;
        QVERIFY(!st::ssh::parseProxyJump("u@[2001:db8::1]:2200, ssh://v@host:23", hops));
        QCOMPARE(hops.size(), std::size_t(2));
        QCOMPARE(QString::fromStdString(hops[0].host), QStringLiteral("2001:db8::1"));
        QCOMPARE(hops[0].port, std::uint16_t(2200));
        QCOMPARE(QString::fromStdString(hops[1].host), QStringLiteral("host"));
        QCOMPARE(hops[1].port, std::uint16_t(23));
        QCOMPARE(QString::fromStdString(st::ssh::toProxyJump(hops)), QStringLiteral("u@[2001:db8::1]:2200,v@host:23"));
        QVERIFY(!st::ssh::parseProxyJump("none", hops));
        QVERIFY(hops.empty());
        QVERIFY(!st::ssh::parseProxyJump("", hops));
    }
    void proxyJumpDefaultUserAndErrors() {
        std::vector<st::ssh::JumpHop> hops;
        QVERIFY(!st::ssh::parseProxyJump("jump", hops, "me"));
        QCOMPARE(QString::fromStdString(hops[0].username), QStringLiteral("me"));
        for (const char* bad : {",a", "a,,b", "h:99999", "h:0", "h:x", "[::1", "bad host", "u@", "-oProxyCommand=x@h"}) {
            QVERIFY2(st::ssh::parseProxyJump(bad, hops), bad);
            QVERIFY(hops.empty());
        }
        std::string many;
        for (int i = 0; i < 9; ++i) many += (i ? ",h" : "h") + std::to_string(i);
        QVERIFY(st::ssh::parseProxyJump(many, hops));
    }
    void sessionConfigValidatesTheJumpChain() {
        st::ssh::SshSessionConfig c;
        c.host = "target";
        c.username = "u";
        QVERIFY(!st::ssh::validate(c));
        st::ssh::JumpHop h;
        h.host = "j";
        h.username = "u";
        c.jumpChain.push_back(h);
        QVERIFY(!st::ssh::validate(c));
        c.jumpChain[0].username = "";
        QVERIFY(st::ssh::validate(c));
        c.jumpChain[0].username = "u";
        c.jumpChain[0].host = "bad host";
        QVERIFY(st::ssh::validate(c));
    }
};

QTEST_APPLESS_MAIN(ForwardingPureTest)
#include "test_forwarding_pure.moc"
