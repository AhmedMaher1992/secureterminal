// Phase 10 part 3: Telnet. The pure protocol (RFC 854/855 with the RFC 1143 Q method: ECHO, SGA, BINARY, NAWS,
// TTYPE, NEW-ENVIRON refused, unknown options refused, loop protection, IAC escaping, bounded subnegotiation),
// a deterministic fuzz of it (chunking must not change the result), and the transport against a scripted Python
// test double (hostile and malformed negotiation, IPv4 and IPv6, connect timeout, cancel, server close, reconnect).
#include <QProcess>
#include <QRandomGenerator>
#include <QtTest>

#include "conn/TelnetProtocol.h"
#include "conn/TelnetTransport.h"
#include "conn_fixture.h"

using namespace st::conn;
using namespace st::conn::telnet;
using st::terminal::TransportState;

namespace {

std::string bytes(std::initializer_list<int> list) {
    std::string out;
    for (int b : list) out += static_cast<char>(b);
    return out;
}

struct Fed {
    std::string terminal;
    std::string reply;
};

Fed feed(TelnetProtocol& p, const std::string& in) {
    Fed f;
    p.receive(in, f.terminal, f.reply);
    return f;
}

/// The Python test double: one scripted Telnet server per scenario.
class Double {
public:
    Double(const QString& scenario, const QString& host = QStringLiteral("127.0.0.1")) {
        m_process.setProgram(QStringLiteral("python"));
        m_process.setArguments({QStringLiteral(ST_TELNET_DOUBLE), QStringLiteral("--host"), host, QStringLiteral("--scenario"), scenario});
        m_process.setProcessChannelMode(QProcess::SeparateChannels);
        m_process.start();
        m_started = m_process.waitForStarted(10000);
        QElapsedTimer t;
        t.start();
        while (m_started && m_port == 0 && t.elapsed() < 15000) {
            m_process.waitForReadyRead(100);
            pump();
        }
    }
    ~Double() {
        m_process.kill();
        m_process.waitForFinished(5000);
    }
    [[nodiscard]] quint16 port() const { return m_port; }
    [[nodiscard]] bool ok() const { return m_started && m_port != 0; }
    /// Collected "EVENT name detail" lines.
    QStringList events() {
        pump();
        return m_events;
    }
    bool waitEvent(const QString& prefix, int ms = 10000) {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < ms) {
            for (const QString& e : events()) {
                if (e.startsWith(prefix)) return true;
            }
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            m_process.waitForReadyRead(20);
        }
        return false;
    }
    QString eventValue(const QString& name) {
        for (const QString& e : events()) {
            if (e.startsWith(name + QLatin1Char(' '))) return e.mid(name.size() + 1);
        }
        return {};
    }

private:
    void pump() {
        m_buffer += m_process.readAllStandardOutput();
        int nl;
        while ((nl = m_buffer.indexOf('\n')) >= 0) {
            const QString line = QString::fromUtf8(m_buffer.left(nl)).trimmed();
            m_buffer.remove(0, nl + 1);
            if (line.startsWith(QLatin1String("LISTENING "))) m_port = static_cast<quint16>(line.mid(10).toUInt());
            else if (line.startsWith(QLatin1String("EVENT "))) m_events << line.mid(6);
        }
    }
    QProcess m_process;
    QByteArray m_buffer;
    QStringList m_events;
    quint16 m_port = 0;
    bool m_started = false;
};

TelnetConfig config(const char* host, quint16 port, int timeoutMs = 5000) {
    TelnetConfig c;
    c.endpoint.host = host;
    c.endpoint.port = port;
    c.endpoint.connectTimeout = std::chrono::milliseconds(timeoutMs);
    c.terminalType = "xterm-256color";
    return c;
}

}  // namespace

class TestTelnet : public QObject {
    Q_OBJECT
private slots:
    // ------------------------------------------------------------------------------------------ protocol
    void startOffersTheUsualOptions() {
        TelnetProtocol p;
        std::string reply;
        p.start(reply);
        QCOMPARE(QByteArray::fromStdString(reply),
                 QByteArray::fromStdString(bytes({IAC, DO, OPT_SGA, IAC, DO, OPT_ECHO, IAC, WILL, OPT_NAWS, IAC, WILL, OPT_TTYPE})));
        QVERIFY(p.localEcho());  // until the server agrees to echo
        // The server agrees: no answers to answers (RFC 1143), and NAWS goes out with the current size at once.
        std::string term;
        reply.clear();
        p.setWindowSize(132, 255, reply);  // 255 must be doubled inside the subnegotiation
        QVERIFY(reply.empty());            // NAWS not enabled yet: nothing to send
        const Fed f = feed(p, bytes({IAC, WILL, OPT_SGA, IAC, WILL, OPT_ECHO, IAC, DO, OPT_NAWS, IAC, DO, OPT_TTYPE}));
        QCOMPARE(QByteArray::fromStdString(f.reply), QByteArray::fromStdString(bytes({IAC, SB, OPT_NAWS, 0, 132, 0, 255, 255, IAC, SE})));
        QVERIFY(!p.localEcho());
        QVERIFY(p.enabled(Side::Him, OPT_ECHO) && p.enabled(Side::Him, OPT_SGA));
        QVERIFY(p.enabled(Side::Us, OPT_NAWS) && p.enabled(Side::Us, OPT_TTYPE));
        // Resizing sends NAWS again.
        reply.clear();
        p.setWindowSize(80, 24, reply);
        QCOMPARE(QByteArray::fromStdString(reply), QByteArray::fromStdString(bytes({IAC, SB, OPT_NAWS, 0, 80, 0, 24, IAC, SE})));
        // TTYPE SEND -> IS <type>.
        const Fed t = feed(p, bytes({IAC, SB, OPT_TTYPE, SB_SEND, IAC, SE}));
        QCOMPARE(QByteArray::fromStdString(t.reply), QByteArray::fromStdString(bytes({IAC, SB, OPT_TTYPE, SB_IS}) + "xterm-256color" + bytes({IAC, SE})));
        QCOMPARE(int(p.stats().ttypeSent), 1);
    }

    void serverInitiatedNegotiationIsAnsweredOnce() {
        TelnetProtocol p;  // no start(): a server that speaks first (busybox telnetd does)
        Fed f = feed(p, bytes({IAC, WILL, OPT_ECHO, IAC, DO, OPT_NAWS, IAC, DO, OPT_TTYPE, IAC, WILL, OPT_BINARY, IAC, DO, OPT_BINARY}));
        QCOMPARE(QByteArray::fromStdString(f.reply),
                 QByteArray::fromStdString(bytes({IAC, DO, OPT_ECHO, IAC, WILL, OPT_NAWS, IAC, SB, OPT_NAWS, 0, 80, 0, 24, IAC, SE, IAC, WILL, OPT_TTYPE,
                                                  IAC, DO, OPT_BINARY, IAC, WILL, OPT_BINARY})));
        // Repeating an enabled state is not answered.
        f = feed(p, bytes({IAC, WILL, OPT_ECHO, IAC, DO, OPT_NAWS}));
        QVERIFY(f.reply.empty());
        // The server turns ECHO off: acknowledged once, the client echoes again.
        f = feed(p, bytes({IAC, WONT, OPT_ECHO}));
        QCOMPARE(QByteArray::fromStdString(f.reply), QByteArray::fromStdString(bytes({IAC, DONT, OPT_ECHO})));
        QVERIFY(p.localEcho());
    }

    void newEnvironAndUnknownOptionsAreRefused() {
        TelnetProtocol p;
        Fed f = feed(p, bytes({IAC, DO, OPT_NEW_ENVIRON, IAC, SB, OPT_NEW_ENVIRON, SB_SEND, IAC, SE}));
        QCOMPARE(QByteArray::fromStdString(f.reply), QByteArray::fromStdString(bytes({IAC, WONT, OPT_NEW_ENVIRON})));  // no IS, no variables
        f = feed(p, bytes({IAC, DO, OPT_ECHO, IAC, WILL, 200, IAC, DO, 36, IAC, WILL, OPT_TTYPE}));  // we never echo; X-DISPLAY, ENVIRON
        QCOMPARE(QByteArray::fromStdString(f.reply),
                 QByteArray::fromStdString(bytes({IAC, WONT, OPT_ECHO, IAC, DONT, 200, IAC, WONT, 36, IAC, DONT, OPT_TTYPE})));
        QCOMPARE(int(p.stats().refused), 5);
        // Explicitly allowed, NEW-ENVIRON answers with an empty list: still no variable leaves the machine.
        TelnetProtocol allowed(Settings{"vt100", true});
        f = feed(allowed, bytes({IAC, DO, OPT_NEW_ENVIRON, IAC, SB, OPT_NEW_ENVIRON, SB_SEND, IAC, SE}));
        QCOMPARE(QByteArray::fromStdString(f.reply),
                 QByteArray::fromStdString(bytes({IAC, WILL, OPT_NEW_ENVIRON, IAC, SB, OPT_NEW_ENVIRON, SB_IS, IAC, SE})));
    }

    // A server that keeps toggling an option gets answers for at most kMaxChangesPerOption changes, then none.
    void negotiationLoopsAreCutOff() {
        TelnetProtocol p;
        std::string storm;
        for (int i = 0; i < 500; ++i) storm += bytes({IAC, WILL, OPT_ECHO, IAC, WONT, OPT_ECHO, IAC, DO, OPT_SGA, IAC, DONT, OPT_SGA});
        const Fed f = feed(p, storm);
        const std::size_t answers = f.reply.size() / 3;
        QVERIFY2(answers <= 2 * TelnetProtocol::kMaxChangesPerOption, qPrintable(QString::number(answers)));
        QVERIFY(p.frozen(OPT_ECHO) && p.frozen(OPT_SGA));
        QVERIFY(p.stats().loopsPrevented > 900);
        QVERIFY(f.terminal.empty());
        // Data still flows.
        const Fed after = feed(p, "still alive");
        QCOMPARE(QString::fromStdString(after.terminal), QString("still alive"));
    }

    void dataCrRulesBinaryAndIacEscaping() {
        TelnetProtocol p;
        Fed f = feed(p, std::string("a\r\0b\r\nc\xff\xff" "d", 10));
        QCOMPARE(QByteArray::fromStdString(f.terminal), QByteArray("a\rb\r\nc\xff" "d", 8));
        // In BINARY mode CR NUL is data.
        feed(p, bytes({IAC, WILL, OPT_BINARY}));
        f = feed(p, std::string("x\r\0y", 4));
        QCOMPARE(QByteArray::fromStdString(f.terminal), QByteArray("x\r\0y", 4));
        // Sending: IAC doubled; Enter = CR LF in NVT mode, plain CR once we transmit in binary.
        std::string out;
        p.send(std::string("ls\xff\r", 4), out);
        QCOMPARE(QByteArray::fromStdString(out), QByteArray("ls\xff\xff\r\n", 6));
        feed(p, bytes({IAC, DO, OPT_BINARY}));
        out.clear();
        p.send("ls\r", out);
        QCOMPARE(QByteArray::fromStdString(out), QByteArray("ls\r"));
    }

    void subnegotiationIsBoundedAndMalformedOnesEndCleanly() {
        TelnetProtocol p;
        std::string big = bytes({IAC, SB, OPT_TTYPE, SB_SEND});
        big += std::string(100000, 'A');
        big += bytes({IAC, SE});
        Fed f = feed(p, big + "ok");
        QCOMPARE(QString::fromStdString(f.terminal), QString("ok"));
        QVERIFY(f.reply.empty());  // an oversized subnegotiation is dropped, not acted on
        QVERIFY(p.stats().subnegotiationBytesDropped >= 100000 - TelnetProtocol::kMaxSubnegotiation);
        // IAC x inside SB ends it; x is read as a command (here NOP), data continues.
        f = feed(p, bytes({IAC, SB, OPT_NAWS, 1, 2, IAC, NOP}) + "next");
        QCOMPARE(QString::fromStdString(f.terminal), QString("next"));
        // IAC split across chunks.
        f = feed(p, std::string("x\xff", 2));
        Fed g = feed(p, std::string("\xff" "y", 2));
        QCOMPARE(QByteArray::fromStdString(f.terminal + g.terminal), QByteArray("x\xffy"));
        // A hostile terminal type setting cannot inject protocol bytes.
        TelnetProtocol hostile(Settings{std::string("vt100") + char(IAC) + char(SE), false});
        std::string r;
        hostile.start(r);
        feed(hostile, bytes({IAC, DO, OPT_TTYPE}));
        f = feed(hostile, bytes({IAC, SB, OPT_TTYPE, SB_SEND, IAC, SE}));
        QVERIFY(QByteArray::fromStdString(f.reply).contains("xterm-256color"));
    }

    // Deterministic fuzz: random and mutated streams never crash, replies stay well-formed and bounded, and splitting a
    // stream into arbitrary chunks gives the same terminal data and the same replies as feeding it at once.
    void fuzzChunkingIsTransparentAndRepliesAreWellFormed() {
        QRandomGenerator rng(20261207);
        const std::vector<int> interesting = {IAC, SB, SE, WILL, WONT, DO, DONT, OPT_ECHO, OPT_SGA, OPT_BINARY, OPT_NAWS, OPT_TTYPE,
                                              OPT_NEW_ENVIRON, SB_SEND, '\r', '\n', 0};
        for (int round = 0; round < 3000; ++round) {
            std::string in;
            const int len = rng.bounded(1, 600);
            for (int i = 0; i < len; ++i) {
                in += static_cast<char>(rng.bounded(3) == 0 ? interesting[static_cast<std::size_t>(rng.bounded(static_cast<int>(interesting.size())))]
                                                              : rng.bounded(256));
            }
            TelnetProtocol whole;
            std::string startA;
            whole.start(startA);
            const Fed a = feed(whole, in);
            TelnetProtocol pieces;
            std::string startB;
            pieces.start(startB);
            Fed b;
            for (std::size_t pos = 0; pos < in.size();) {
                const std::size_t n = std::min<std::size_t>(in.size() - pos, static_cast<std::size_t>(rng.bounded(1, 8)));
                pieces.receive(std::string_view(in).substr(pos, n), b.terminal, b.reply);
                pos += n;
            }
            QCOMPARE(QByteArray::fromStdString(b.terminal), QByteArray::fromStdString(a.terminal));
            QCOMPARE(QByteArray::fromStdString(b.reply), QByteArray::fromStdString(a.reply));
            QVERIFY(a.terminal.size() <= in.size());
            QVERIFY(a.reply.size() <= 4 * in.size() + 64);
            // Replies are only commands and subnegotiations: every byte belongs to IAC WILL/WONT/DO/DONT x or IAC SB ... IAC SE.
            const std::string& r = a.reply;
            for (std::size_t i = 0; i < r.size();) {
                QVERIFY(static_cast<unsigned char>(r[i]) == IAC && i + 1 < r.size());
                const auto verb = static_cast<unsigned char>(r[i + 1]);
                if (verb == SB) {
                    const auto end = r.find(bytes({IAC, SE}), i + 2);
                    QVERIFY(end != std::string::npos);
                    i = end + 2;
                } else {
                    QVERIFY(verb == WILL || verb == WONT || verb == DO || verb == DONT);
                    i += 3;
                }
            }
        }
    }

    // --------------------------------------------------------------------------------- transport + double
    void normalSessionOverIpv4AndIpv6() {
        for (const char* host : {"127.0.0.1", "::1"}) {
            Double d(QStringLiteral("normal"), QString::fromLatin1(host));
            QVERIFY2(d.ok(), host);
            TelnetTransport t(config(host, d.port()));
            conntest::Collector got(t);
            t.resize({100, 40});
            t.open();
            QTRY_VERIFY_WITH_TIMEOUT(got.data.contains("login: "), 10000);
            QVERIFY(d.waitEvent(QStringLiteral("ttype xterm-256color")));
            QVERIFY(d.waitEvent(QStringLiteral("naws 100x40")));
            t.write("alice\r");
            QTRY_VERIFY_WITH_TIMEOUT(got.data.contains("ok: alice"), 10000);
            QCOMPARE(got.data.count("alice"), 2);  // the server echoes (WILL ECHO accepted): no local echo on top
            t.resize({120, 50});
            QVERIFY(d.waitEvent(QStringLiteral("naws 120x50")));
            t.write("size\r");
            QTRY_VERIFY_WITH_TIMEOUT(got.data.contains("size=120x50"), 10000);
            QSignalSpy ended(&t, &StreamTransport::ended);
            t.write("quit\r");
            QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 10000);
            QCOMPARE(ended.at(0).at(0).value<StreamTransport::EndKind>(), StreamTransport::EndKind::RemoteClosedAfterInput);
        }
    }

    void hostileNegotiationIsSurvived() {
        {
            Double d(QStringLiteral("loop"));
            QVERIFY(d.ok());
            TelnetTransport t(config("127.0.0.1", d.port()));
            conntest::Collector got(t);
            t.open();
            QTRY_VERIFY_WITH_TIMEOUT(got.data.contains("ALIVE"), 15000);
            const int answers = d.eventValue(QStringLiteral("answers")).toInt();
            qInfo() << "answers to a 2000-command toggle storm:" << answers;
            QVERIFY2(answers <= 4 + 2 * TelnetProtocol::kMaxChangesPerOption + 4, qPrintable(QString::number(answers)));
            t.write("x\r");
            QVERIFY(d.waitEvent(QStringLiteral("line x")));
        }
        {
            Double d(QStringLiteral("hostile-sb"));
            TelnetTransport t(config("127.0.0.1", d.port()));
            conntest::Collector got(t);
            t.open();
            QTRY_VERIFY_WITH_TIMEOUT(got.data.contains("ALIVE"), 15000);
            QVERIFY(got.data.contains("before\xff" "after"));
            QVERIFY(!got.data.contains("AAAA"));  // the oversized subnegotiation never reached the screen
            t.write("y\r");
            QVERIFY(d.waitEvent(QStringLiteral("line y")));
        }
        {
            Double d(QStringLiteral("environ"));
            TelnetTransport t(config("127.0.0.1", d.port()));
            conntest::Collector got(t);
            t.open();
            QTRY_VERIFY_WITH_TIMEOUT(got.data.contains("ALIVE"), 15000);
            t.write("z\r");
            QVERIFY(d.waitEvent(QStringLiteral("subs")));
            QCOMPARE(d.eventValue(QStringLiteral("subs")), QString("0"));  // no NEW-ENVIRON IS: no variables sent
            QVERIFY(d.events().contains(QStringLiteral("cmd WONT 39")));
        }
        {
            Double d(QStringLiteral("unknown"));
            TelnetTransport t(config("127.0.0.1", d.port()));
            conntest::Collector got(t);
            t.open();
            QTRY_VERIFY_WITH_TIMEOUT(got.data.contains("ALIVE"), 15000);
            QVERIFY(d.waitEvent(QStringLiteral("expected")));
            QCOMPARE(d.eventValue(QStringLiteral("refusals")), d.eventValue(QStringLiteral("expected")));
        }
    }

    void serverCloseAndReconnect() {
        Double d(QStringLiteral("reconnect"));
        QVERIFY(d.ok());
        TelnetTransport t(config("127.0.0.1", d.port()));
        conntest::Collector got(t);
        QSignalSpy ended(&t, &StreamTransport::ended);
        t.open();
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 10000);
        QCOMPARE(ended.at(0).at(0).value<StreamTransport::EndKind>(), StreamTransport::EndKind::RemoteClosed);
        QVERIFY(got.data.contains("bye"));
        t.open();  // the same transport opens a fresh connection (how a reconnect continues in the pane)
        QTRY_VERIFY_WITH_TIMEOUT(got.data.contains("second"), 10000);
        QVERIFY(t.state() == TransportState::Open);
    }

    void connectTimeoutAndCancel() {
        TelnetTransport slow(config("10.255.255.1", 23, 1500));
        QSignalSpy failed(&slow, &StreamTransport::connectionFailed);
        QElapsedTimer clock;
        clock.start();
        slow.open();
        QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 10000);
        qInfo() << "Telnet connect to a black hole failed after" << clock.elapsed() << "ms";
        QVERIFY(clock.elapsed() < 5000);
        TelnetTransport cancelled(config("10.255.255.1", 23, 30000));
        QSignalSpy ended(&cancelled, &StreamTransport::ended);
        cancelled.open();
        QTest::qWait(300);
        clock.restart();
        cancelled.close();
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 5000);
        QVERIFY(clock.elapsed() < 1500);
    }
};

QTEST_GUILESS_MAIN(TestTelnet)
#include "test_telnet.moc"
