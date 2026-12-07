// Phase 10 connection layer: newline mapping, the conservative Telnet baseline, the generic stream transport over TCP
// (IPv4 and IPv6 loopback peers), connect failures and timeouts, bounded cancel, classification of a remote close, flow
// control under a flood, and the serial transport over an in-process port.
#include <QElapsedTimer>
#include <QtTest>

#include <condition_variable>
#include <deque>

#include "conn/LineMapping.h"
#include "conn/RawTcpTransport.h"
#include "conn/SerialTransport.h"
#include "conn/TelnetProtocol.h"
#include "conn/TelnetTransport.h"
#include "conn_fixture.h"

using namespace st::conn;
using namespace conntest;
using st::terminal::TransportState;

namespace {

std::string sv(const char* s, std::size_t n) { return std::string(s, n); }

/// A serial port in memory: what is written comes back as received data (a loopback plug).
class LoopPort final : public SerialPort {
public:
    struct Shared {
        std::mutex mutex;
        std::condition_variable cv;
        std::string rx;
        bool wake = false;
        bool dtr = false, rts = false;
        int breaks = 0;
        bool opened = false;
    };
    explicit LoopPort(std::shared_ptr<Shared> s) : m_s(std::move(s)) {}
    std::optional<ConnError> open(const SerialConfig&) override {
        std::lock_guard l(m_s->mutex);
        m_s->opened = true;
        return std::nullopt;
    }
    void close() noexcept override {
        std::lock_guard l(m_s->mutex);
        m_s->opened = false;
    }
    Op startRead(char* buffer, std::size_t capacity) override {
        std::lock_guard l(m_s->mutex);
        m_buffer = buffer;
        m_capacity = capacity;
        if (m_s->rx.empty()) return Op{Op::Status::Pending, 0, {}};
        return take();
    }
    Op finishRead() override {
        std::lock_guard l(m_s->mutex);
        return take();
    }
    Op startWrite(const char* data, std::size_t size) override {
        {
            std::lock_guard l(m_s->mutex);
            m_s->rx.append(data, size);
        }
        m_s->cv.notify_all();
        return Op{Op::Status::Done, size, {}};
    }
    Op finishWrite() override { return Op{Op::Status::Done, 0, {}}; }
    Ready wait(bool readPending, bool, std::chrono::milliseconds timeout) override {
        std::unique_lock l(m_s->mutex);
        m_s->cv.wait_for(l, timeout, [&] { return m_s->wake || (readPending && !m_s->rx.empty()); });
        Ready r;
        r.woken = m_s->wake;
        m_s->wake = false;
        r.read = readPending && !m_s->rx.empty();
        return r;
    }
    void cancelAll() noexcept override {}
    void wake() noexcept override {
        {
            std::lock_guard l(m_s->mutex);
            m_s->wake = true;
        }
        m_s->cv.notify_all();
    }
    std::optional<ConnError> setLines(bool dtr, bool rts) override {
        std::lock_guard l(m_s->mutex);
        m_s->dtr = dtr;
        m_s->rts = rts;
        return std::nullopt;
    }
    std::optional<ConnError> sendBreak(std::chrono::milliseconds) override {
        std::lock_guard l(m_s->mutex);
        ++m_s->breaks;
        return std::nullopt;
    }
    std::optional<ModemLines> modemLines() override { return ModemLines{true, true, false, false}; }
    std::optional<ConnError> checkPresent() override { return std::nullopt; }

private:
    Op take() {  // caller holds the mutex
        const std::size_t n = std::min(m_capacity, m_s->rx.size());
        std::memcpy(m_buffer, m_s->rx.data(), n);
        m_s->rx.erase(0, n);
        return Op{Op::Status::Done, n, {}};
    }
    std::shared_ptr<Shared> m_s;
    char* m_buffer = nullptr;
    std::size_t m_capacity = 0;
};

TcpEndpoint endpoint(const char* host, std::uint16_t port, int timeoutMs = 5000) {
    TcpEndpoint e;
    e.host = host;
    e.port = port;
    e.connectTimeout = std::chrono::milliseconds(timeoutMs);
    return e;
}

}  // namespace

class TestConn : public QObject {
    Q_OBJECT
private slots:
    // ------------------------------------------------------------------------------------------ pure parts
    void lineMappingTranslatesEnterAndOptionallyEchoes() {
        LineMapping crlf({false, NewlineMode::CrLf, false});
        QCOMPARE(QString::fromStdString(crlf.outgoing("ls\r")), QString("ls\r\n"));
        QCOMPARE(QString::fromStdString(crlf.outgoing("a\r\nb\r")), QString("a\r\nb\r\n"));  // a pasted CR LF stays one newline
        QCOMPARE(QString::fromStdString(crlf.outgoing("x\r")), QString("x\r\n"));
        QCOMPARE(QString::fromStdString(crlf.outgoing("\n")), QString());  // the LF of a CR LF split across two chunks
        QCOMPARE(QString::fromStdString(crlf.outgoing("\n")), QString("\n"));  // a bare LF is passed on
        LineMapping lf({false, NewlineMode::Lf, false});
        QCOMPARE(QString::fromStdString(lf.outgoing("q\r")), QString("q\n"));
        LineMapping cr({false, NewlineMode::Cr, false});
        QCOMPARE(QString::fromStdString(cr.outgoing("q\r")), QString("q\r"));
        QVERIFY(cr.echo("abc").empty());
        LineMapping echo({true, NewlineMode::Cr, true});
        QCOMPARE(QString::fromStdString(echo.echo("hi\r")), QString("hi\r\n"));
        QCOMPARE(QString::fromStdString(echo.echo("x\x7f")), QString("x\b \b"));
        QCOMPARE(QString::fromStdString(echo.echo("\x1b[A")), QString("[A"));  // ESC is not echoed (cursor keys stay invisible)
        QCOMPARE(QString::fromStdString(echo.incoming("a\nb\r\nc")), QString("a\r\nb\r\nc"));
        const std::string first = echo.incoming("\r");  // a CR LF split across two reads stays one line end
        const std::string second = echo.incoming("\n");
        QCOMPARE(QString::fromStdString(first + second), QString("\r\n"));
    }

    void telnetBaselineRefusesOptionsAndEscapesIac() {
        telnet::TelnetProtocol p;
        std::string term, reply;
        const char in[] = "hi\xff\xfb\x01\xff\xfd\x18" "a\xff\xff" "b\r\0c\r\nd\xff\xfa\x18\x01\xff\xf0" "e\xff\xf1";
        p.receive(std::string_view(in, sizeof in - 1), term, reply);
        QCOMPARE(QByteArray::fromStdString(term), QByteArray("hia\xff" "b\rc\r\nde", 11));
        QCOMPARE(QByteArray::fromStdString(reply), QByteArray("\xff\xfe\x01\xff\xfc\x18", 6));  // DONT ECHO, WONT TTYPE
        // A refusal is never answered (no loops): WONT/DONT for options that are off produce nothing.
        reply.clear();
        p.receive(std::string_view("\xff\xfc\x01\xff\xfe\x18", 6), term, reply);
        QVERIFY(reply.empty());
        // Subnegotiation is bounded.
        std::string sb = "\xff\xfa\x18";
        sb += std::string(5000, 'x');
        sb += "\xff\xf0" "Z";
        term.clear();
        p.receive(sb, term, reply);
        QCOMPARE(QString::fromStdString(term), QString("Z"));
        QVERIFY(p.stats().subnegotiationBytesDropped >= 5000 - telnet::TelnetProtocol::kMaxSubnegotiation);
        // Typed bytes: IAC doubled, Enter is CR LF, a pasted CR LF stays one line end, a bare LF too.
        std::string out;
        p.send(std::string_view("a\xff" "b\r", 4), out);
        p.send("x\r\ny\n", out);
        QCOMPARE(QByteArray::fromStdString(out), QByteArray("a\xff\xff" "b\r\nx\r\ny\r\n", 12));
    }

    // ---------------------------------------------------------------------------------- raw TCP transport
    void rawTcpRoundTripOverIpv4AndIpv6() {
        for (const char* host : {"127.0.0.1", "::1"}) {
            TcpPeer peer([](auto s, TcpPeer& p) {
                p.readUntil(s, [](const QByteArray& r) { return r.endsWith("\r\n"); });
                p.sendAll(s, "you said: " + p.received());
                p.readUntil(s, [](const QByteArray&) { return false; }, 2000);  // stay open until the client goes
            }, host);
            QVERIFY2(peer.listening(), host);
            RawTcpConfig cfg;
            cfg.endpoint = endpoint(host, peer.port());
            cfg.line = {false, NewlineMode::CrLf, false};
            RawTcpTransport t(cfg);
            Collector got(t);
            t.open();
            QTRY_VERIFY_WITH_TIMEOUT(t.state() == TransportState::Open, 5000);
            t.write("hello\r");
            QTRY_VERIFY_WITH_TIMEOUT(got.data.contains("you said: hello\r\n"), 5000);
            QCOMPARE(peer.received(), QByteArray("hello\r\n"));
            QSignalSpy ended(&t, &StreamTransport::ended);
            t.close();
            QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 3000);
            QCOMPARE(ended.at(0).at(0).value<StreamTransport::EndKind>(), StreamTransport::EndKind::LocalRequest);
            QVERIFY(t.state() == TransportState::Closed);
        }
    }

    void localEchoShowsTypedTextOnce() {
        TcpPeer peer([](auto s, TcpPeer& p) { p.readUntil(s, [](const QByteArray& r) { return r.contains('\r'); }); });
        RawTcpConfig cfg;
        cfg.endpoint = endpoint("127.0.0.1", peer.port());
        cfg.line = {true, NewlineMode::Cr, false};
        RawTcpTransport t(cfg);
        Collector got(t);
        t.open();
        QTRY_VERIFY_WITH_TIMEOUT(t.state() == TransportState::Open, 5000);
        t.write("ab\r");
        QCOMPARE(got.data, QByteArray("ab\r\n"));
        QTRY_COMPARE_WITH_TIMEOUT(peer.received(), QByteArray("ab\r"), 5000);
    }

    void refusedAndUnreachableAreClassifiedFailures() {
        RawTcpConfig cfg;
        cfg.endpoint = endpoint("127.0.0.1", closedPort());
        RawTcpTransport refused(cfg);
        QSignalSpy failed(&refused, &StreamTransport::connectionFailed);
        refused.open();
        QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 10000);
        QCOMPARE(failed.at(0).at(0).toInt(), static_cast<int>(ConnErrorKind::ConnectionRefused));
        QVERIFY(refused.state() == TransportState::Failed);

        // A black-holed address with a 1 s timeout: the attempt ends in about a second, classified as retryable.
        cfg.endpoint = endpoint("10.255.255.1", 23, 1000);
        RawTcpTransport timeout(cfg);
        QSignalSpy timedOut(&timeout, &StreamTransport::connectionFailed);
        QElapsedTimer clock;
        clock.start();
        timeout.open();
        QTRY_COMPARE_WITH_TIMEOUT(timedOut.count(), 1, 10000);
        const auto kind = static_cast<ConnErrorKind>(timedOut.at(0).at(0).toInt());
        qInfo() << "black-holed connect ended after" << clock.elapsed() << "ms as" << st::ssh::toString(kind);
        QVERIFY(kind == ConnErrorKind::ConnectTimeout || kind == ConnErrorKind::NetworkUnreachable);
        QVERIFY(clock.elapsed() < 4000);
    }

    // close() during a long connect ends the attempt promptly and counts as a local request (never retried).
    void cancelDuringConnectIsBounded() {
        RawTcpConfig cfg;
        cfg.endpoint = endpoint("10.255.255.1", 23, 30000);
        RawTcpTransport t(cfg);
        QSignalSpy ended(&t, &StreamTransport::ended);
        QSignalSpy failed(&t, &StreamTransport::connectionFailed);
        t.open();
        QTest::qWait(300);
        QElapsedTimer clock;
        clock.start();
        t.close();
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 5000);
        qInfo() << "cancel during connect took" << clock.elapsed() << "ms";
        QVERIFY(clock.elapsed() < 1500);
        QCOMPARE(failed.count(), 0);
        QCOMPARE(ended.at(0).at(0).value<StreamTransport::EndKind>(), StreamTransport::EndKind::LocalRequest);
        // Destroying a transport that is connecting is bounded as well.
        auto another = std::make_unique<RawTcpTransport>(cfg);
        another->open();
        QTest::qWait(200);
        clock.restart();
        another.reset();
        QVERIFY2(clock.elapsed() < 1500, qPrintable(QString::number(clock.elapsed())));
    }

    // The peer closing on its own is "unexpected" (the reconnect policy may retry it); closing right after our input
    // (exit, logout) is a normal end.
    void remoteCloseIsClassifiedByTheUsersLastInput() {
        {
            TcpPeer peer([](auto s, TcpPeer& p) { p.sendAll(s, "bye\r\n"); });  // closes when the script returns
            RawTcpConfig cfg;
            cfg.endpoint = endpoint("127.0.0.1", peer.port());
            RawTcpTransport t(cfg);
            Collector got(t);
            QSignalSpy ended(&t, &StreamTransport::ended);
            t.open();
            QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 5000);
            QCOMPARE(ended.at(0).at(0).value<StreamTransport::EndKind>(), StreamTransport::EndKind::RemoteClosed);
            QCOMPARE(got.data, QByteArray("bye\r\n"));  // everything received before the end is delivered first
        }
        {
            TcpPeer peer([](auto s, TcpPeer& p) { p.readUntil(s, [](const QByteArray& r) { return r.contains("exit"); }); });
            RawTcpConfig cfg;
            cfg.endpoint = endpoint("127.0.0.1", peer.port());
            RawTcpTransport t(cfg);
            QSignalSpy ended(&t, &StreamTransport::ended);
            t.open();
            QTRY_VERIFY_WITH_TIMEOUT(t.state() == TransportState::Open, 5000);
            t.write("exit\r");
            QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 5000);
            QCOMPARE(ended.at(0).at(0).value<StreamTransport::EndKind>(), StreamTransport::EndKind::RemoteClosedAfterInput);
        }
    }

    // While the session asks for a pause the worker stops reading: the peer is throttled by TCP flow control instead of
    // filling memory. Unpaused, all 64 MiB arrive intact.
    void pausedOutputThrottlesTheSender() {
        const qint64 total = 64ll * 1024 * 1024;
        TcpPeer peer([total](auto s, TcpPeer& p) {
            const QByteArray block(1024 * 1024, 'z');
            for (qint64 sent = 0; sent < total && !p.stopping(); sent += block.size()) {
                if (!p.sendAll(s, block)) return;
            }
            p.readUntil(s, [](const QByteArray&) { return false; }, 1000);
        });
        RawTcpConfig cfg;
        cfg.endpoint = endpoint("127.0.0.1", peer.port());
        RawTcpTransport t(cfg);
        qint64 delivered = 0;
        connect(&t, &st::terminal::TerminalTransport::dataReceived, this, [&](const QByteArray& d) { delivered += d.size(); });
        t.setOutputPaused(true);
        t.open();
        QTRY_VERIFY_WITH_TIMEOUT(t.state() == TransportState::Open, 5000);
        QTest::qWait(1500);
        const auto whilePaused = t.bytesReceived();
        qInfo() << "received while paused:" << whilePaused / 1024 << "KiB of" << total / 1024;
        QVERIFY2(whilePaused <= StreamTransport::kStagingHighWater + 64 * 1024, qPrintable(QString::number(whilePaused)));
        t.setOutputPaused(false);
        QTRY_COMPARE_WITH_TIMEOUT(delivered, total, 60000);
        QCOMPARE(static_cast<qint64>(t.bytesReceived()), total);
    }

    // ---------------------------------------------------------------------------------------- serial (basic)
    void serialTransportOverALoopbackPort() {
        auto shared = std::make_shared<LoopPort::Shared>();
        SerialConfig cfg;
        cfg.port = "COM9";
        cfg.dtr = true;
        cfg.rts = false;
        cfg.line = {false, NewlineMode::CrLf, false};
        SerialTransport t(cfg, [shared] { return std::make_unique<LoopPort>(shared); });
        Collector got(t);
        t.open();
        QTRY_VERIFY_WITH_TIMEOUT(t.state() == TransportState::Open, 5000);
        {
            std::lock_guard l(shared->mutex);
            QVERIFY(shared->opened && shared->dtr && !shared->rts);
        }
        t.write("AT\r");
        QTRY_COMPARE_WITH_TIMEOUT(got.data, QByteArray("AT\r\n"), 5000);  // the loopback returns what was sent
        t.setRts(true);
        t.setDtr(false);
        t.sendBreak(std::chrono::milliseconds(10));
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            std::lock_guard l(shared->mutex);
            return shared->rts && !shared->dtr && shared->breaks == 1;
        }(), 5000);
        QVERIFY(t.rts() && !t.dtr());
        t.close();
        QTRY_VERIFY_WITH_TIMEOUT(t.state() == TransportState::Closed, 5000);
        std::lock_guard l(shared->mutex);
        QVERIFY(!shared->opened);
    }

    void telnetTransportStartsInLocalEchoAndRefuses() {
        TcpPeer peer([](auto s, TcpPeer& p) {
            p.sendAll(s, QByteArray("\xff\xfd\x18login: ", 10));  // DO TTYPE + a prompt
            p.readUntil(s, [](const QByteArray& r) { return r.endsWith("\r\n"); });
        });
        TelnetConfig cfg;
        cfg.endpoint = endpoint("127.0.0.1", peer.port());
        TelnetTransport t(cfg);
        Collector got(t);
        t.open();
        QTRY_VERIFY_WITH_TIMEOUT(got.data.contains("login: "), 5000);
        QVERIFY(!got.data.contains('\xff'));
        t.write("root\r");
        QTRY_VERIFY_WITH_TIMEOUT(peer.received().endsWith("root\r\n"), 5000);
        QVERIFY(peer.received().startsWith(QByteArray("\xff\xfc\x18", 3)));  // WONT TTYPE
        QVERIFY(got.data.contains("root\r\n"));  // the server did not offer ECHO: the client echoes
    }
};

QTEST_GUILESS_MAIN(TestConn)
#include "test_conn.moc"
