#include <algorithm>
#include <QSignalSpy>
#include <QtTest>

#include "terminal/LoopbackTransport.h"
#include "terminal/TerminalSession.h"
#include "thread_cpu.h"

using namespace st::terminal;
using namespace st::term;

namespace {
std::string rowText(const Terminal& t, int row) {
    std::string out;
    for (const Cell& c : t.screen().row(row).cells) {
        if (!c.isContinuation()) {
            appendCellText(out, c, t.clusters());
        }
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out;
}
}  // namespace

class TestSession : public QObject {
    Q_OBJECT
private slots:
    void enqueueIsParsedOnTheEventLoop() {
        TerminalSession s({40, 5, 100});
        QSignalSpy updated(&s, &TerminalSession::updated);
        s.enqueue("hello\r\nworld");
        QCOMPARE(rowText(s.terminal(), 0), std::string());  // nothing parsed synchronously
        QVERIFY(s.pendingBytes() > 0);
        QTRY_COMPARE(rowText(s.terminal(), 1), std::string("world"));
        QCOMPARE(rowText(s.terminal(), 0), std::string("hello"));
        QCOMPARE(s.pendingBytes(), qint64{0});
        QVERIFY(updated.count() >= 1);
    }

    void feedNowIsSynchronous() {
        TerminalSession s({40, 5, 100});
        s.feedNow("abc");
        QCOMPARE(rowText(s.terminal(), 0), std::string("abc"));
    }

    void largeOutputIsParsedInSlicesSoTheEventLoopStaysResponsive() {
        TerminalSession s({80, 24, 1000});
        s.setSliceBudget(std::chrono::microseconds(1));  // one chunk per slice
        QByteArray big;
        for (int i = 0; i < 40000; ++i) {
            big += "line " + QByteArray::number(i) + " of a large burst of output\r\n";
        }
        QVERIFY(big.size() > 1000000);
        QSignalSpy updated(&s, &TerminalSession::updated);
        qint64 pendingAfterFirstSlice = -1;
        connect(&s, &TerminalSession::updated, this, [&] {
            if (pendingAfterFirstSlice < 0) {
                pendingAfterFirstSlice = s.pendingBytes();
            }
        });
        s.enqueue(big);

        QElapsedTimer timer;
        timer.start();
        while (s.pendingBytes() > 0 && timer.elapsed() < 60000) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        }
        QCOMPARE(s.pendingBytes(), qint64{0});
        QVERIFY2(pendingAfterFirstSlice > 0, "everything was parsed in a single blocking call");
        QVERIFY2(updated.count() > 10, qPrintable(QString::number(updated.count())));
        QCOMPARE(s.terminal().scrollbackSize(), std::size_t{1000});
    }

    // Risk 8: on a slow parser (unoptimised build) a fixed 64 KB step overran the 8 ms slice by far and a fixed 4 MB
    // high-water mark held tens of seconds of parsing. The step and the mark now follow the measured parse rate.
    void parseStepAndHighWaterFollowTheMeasuredRate() {
        TerminalSession s({80, 24, 1000});
        QCOMPARE(s.parseRate(), 0.0);
        QByteArray flood;
        while (flood.size() < 4 * 1024 * 1024) {
            flood += "y\r\n";
        }
        s.enqueue(flood);
        QElapsedTimer timer;
        timer.start();
        // Phase 16: a slice is judged by what this thread computed in it, and how often slices take long is limited as well.
        // Until then the longest one alone decided, by the clock on the wall: on the development machine Windows sometimes
        // holds a thread up for 60 to 70 ms (a program that only calculates, too), and one such pause failed the test.
        struct Slice {
            double wallMs = 0;
            std::uint64_t cycles = 0;
        };
        std::vector<Slice> slices;
        const testcpu::ThreadClock clock;
        while (s.pendingBytes() > 0 && timer.elapsed() < 120000) {
            const std::uint64_t before = testcpu::ThreadClock::cycles();
            QElapsedTimer slice;
            slice.start();
            QCoreApplication::processEvents(QEventLoop::AllEvents);
            slices.push_back({static_cast<double>(slice.nsecsElapsed()) / 1e6, testcpu::ThreadClock::cycles() - before});
        }
        QCOMPARE(s.pendingBytes(), qint64{0});
        QVERIFY(s.parseRate() > 0.0);
        const auto expectedHigh = std::clamp<qint64>(static_cast<qint64>(s.parseRate() * 0.25), 64 * 1024, 4 * 1024 * 1024);
        QCOMPARE(s.highWater(), expectedHigh);
        QVERIFY(s.parseStep() >= 256 && s.parseStep() <= 64 * 1024);
        double worstWall = 0, worstComputed = 0;
        int tookLong = 0;
        QStringList examples;
        for (const Slice& one : slices) {
            const double computed = clock.toMs(one.cycles);
            worstWall = std::max(worstWall, one.wallMs);
            worstComputed = std::max(worstComputed, computed);
            if (one.wallMs > 20) {
                ++tookLong;
                if (examples.size() < 10) examples << QStringLiteral("%1 ms (computed %2)").arg(one.wallMs, 0, 'f', 1).arg(computed, 0, 'f', 1);
            }
        }
        const QString what = QStringLiteral("%1 slices at %2 KB/s; longest %3 ms, most computed in one %4 ms; %5 took more than 20 ms: %6")
                                 .arg(slices.size()).arg(s.parseRate() / 1024, 0, 'f', 0).arg(worstWall, 0, 'f', 1).arg(worstComputed, 0, 'f', 1)
                                 .arg(tookLong).arg(examples.join(QStringLiteral(", ")));
        qInfo().noquote() << what;
        // One slice is the 8 ms budget plus at most one step of about 2 ms. Measured: 10 to 12 ms.
        QVERIFY2(worstComputed < 20, qPrintable(what));
        // Held up by something else: now and then (measured: up to 4 in a run), never as a rule.
        QVERIFY2(tookLong <= std::max<int>(5, static_cast<int>(slices.size()) / 50), qPrintable(what));
    }

    void utf8SplitAcrossEnqueuedChunksIsReassembled() {
        TerminalSession s({40, 3, 10});
        const QByteArray text = QString::fromUtf8("中é😀").toUtf8();
        for (const char c : text) {
            s.enqueue(QByteArray(1, c));
        }
        QTRY_COMPARE(rowText(s.terminal(), 0), std::string("中é😀"));
    }

    void keysAndTextReachTheTransportAsBytes() {
        TerminalSession s({40, 3, 10});
        QSignalSpy out(&s, &TerminalSession::outputReady);
        KeyEvent up;
        up.key = Key::Up;
        s.sendKey(up);
        s.feedNow("\x1b[?1h");  // application cursor keys
        s.sendKey(up);
        s.sendText(QString::fromUtf8("é"));
        QCOMPARE(out.count(), 3);
        QCOMPARE(out.at(0).at(0).toByteArray(), QByteArray("\x1b[A"));
        QCOMPARE(out.at(1).at(0).toByteArray(), QByteArray("\x1bOA"));
        QCOMPARE(out.at(2).at(0).toByteArray(), QByteArray("\xC3\xA9"));
    }

    void pasteIsBracketedOnlyWhenRequested() {
        TerminalSession s({40, 3, 10});
        QSignalSpy out(&s, &TerminalSession::outputReady);
        s.paste("a\nb");
        QCOMPARE(out.takeFirst().at(0).toByteArray(), QByteArray("a\rb"));
        s.feedNow("\x1b[?2004h");
        s.paste("a\nb");
        QCOMPARE(out.takeFirst().at(0).toByteArray(), QByteArray("\x1b[200~a\rb\x1b[201~"));
    }

    void terminalResponsesAreForwarded() {
        TerminalSession s({40, 5, 10});
        QSignalSpy out(&s, &TerminalSession::outputReady);
        s.feedNow("\x1b[3;4H\x1b[6n");
        QCOMPARE(out.count(), 1);
        QCOMPARE(out.at(0).at(0).toByteArray(), QByteArray("\x1b[3;4R"));
    }

    void titleAndBellSignals() {
        TerminalSession s({40, 5, 10});
        QSignalSpy title(&s, &TerminalSession::titleChanged);
        QSignalSpy bell(&s, &TerminalSession::bell);
        s.feedNow("\x1b]0;日本語\a\a");
        QCOMPARE(title.count(), 1);
        QCOMPARE(title.at(0).at(0).toString(), QString::fromUtf8("日本語"));
        QCOMPARE(bell.count(), 1);
    }

    void transportIntegrationEchoesKeysAndForwardsResize() {
        TerminalSession s({40, 5, 100});
        LoopbackTransport transport;
        s.attachTransport(&transport);
        transport.open();

        s.sendText("hi");
        KeyEvent enter;
        enter.key = Key::Enter;
        s.sendKey(enter);
        KeyEvent up;
        up.key = Key::Up;
        s.sendKey(up);  // shown as ^[[A by the echo transport
        QTRY_COMPARE(rowText(s.terminal(), 0), std::string("hi"));
        QTRY_COMPARE(rowText(s.terminal(), 1), std::string("^[[A"));

        s.resize(100, 30);
        QCOMPARE(transport.size().columns, std::uint16_t{100});
        QCOMPARE(transport.size().rows, std::uint16_t{30});
    }

    void selectionIsClearedOnResizeAndScreenSwitch() {
        TerminalSession s({20, 4, 100});
        s.feedNow("hello");
        s.selection().begin({s.terminal().screenTopLine(), 0}, SelectionMode::Character, s.terminal());
        s.selection().extend({s.terminal().screenTopLine(), 3}, s.terminal());
        QCOMPARE(s.selectedText(), QString("hell"));
        s.resize(30, 6);
        QVERIFY(!s.selection().active());

        s.selection().begin({s.terminal().screenTopLine(), 0}, SelectionMode::Character, s.terminal());
        s.feedNow("\x1b[?1049h");
        QVERIFY(!s.selection().active());
    }

    void resizeIsIdempotent() {
        TerminalSession s({20, 4, 100});
        QSignalSpy resized(&s, &TerminalSession::resized);
        s.resize(20, 4);
        QCOMPARE(resized.count(), 0);
        s.resize(30, 8);
        QCOMPARE(resized.count(), 1);
    }

    void loopbackShowsControlCharactersInCaretNotation() {
        LoopbackTransport t;
        t.open();
        QSignalSpy data(&t, &TerminalTransport::dataReceived);
        t.write("\x03\r\x7f");
        QCOMPARE(data.at(0).at(0).toByteArray(), QByteArray("^C\r\n\b \b"));
        LoopbackTransport closed;
        QSignalSpy none(&closed, &TerminalTransport::dataReceived);
        closed.write("x");
        QCOMPARE(none.count(), 0);
    }
};

QTEST_MAIN(TestSession)
#include "test_session.moc"
