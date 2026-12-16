// Phase 16 part 3: the send queue (docs/terminal/send-queue.md). First on its own with rules of the test's making, then in panes
// with real connections whose peers record every byte and when it came: pacing, locks and disconnects in the middle of a
// line, password prompts, typing meanwhile, several panes at once, and memory behind a peer that reads slowly.
#include <winsock2.h>  // before everything that includes windows.h

#include <QApplication>
#include <QElapsedTimer>
#include <QLabel>
#include <QPushButton>
#include <QSignalSpy>
#include <QtTest>
#include <atomic>
#include <filesystem>
#include <mutex>
#include <numeric>

#include "app/Settings.h"
#include "conn/StreamTransport.h"
#include "conn_fixture.h"
#include "security/InMemoryCredentialStore.h"
#include "security/PasswordLock.h"
#include "sessions/SessionManager.h"
#include "terminal/TerminalSession.h"
#include "terminal/TerminalTransport.h"
#include "ui/ActiveTerminal.h"
#include "ui/LockService.h"
#include "ui/MainWindow.h"
#include "ui/SendQueue.h"
#include "ui/WorkspaceController.h"
#include "ui/WorkspaceView.h"

using namespace st::ui;
using namespace st::workspace;
using namespace st::sessions;
using st::security::SecureString;

namespace {

std::vector<std::uint8_t> quickHash(std::string_view password, const std::vector<std::uint8_t>&) { return {password.begin(), password.end()}; }

SendPacing pace(int character, int line = 0, const char* prompt = "", bool regex = false, int timeout = 10000) {
    SendPacing p;
    p.charDelayMs = character;
    p.lineDelayMs = line;
    p.prompt = prompt;
    p.promptRegex = regex;
    p.promptTimeoutMs = timeout;
    return p;
}

/// The queue with rules the test sets, and what it wrote when.
struct Bench {
    std::optional<QString> refused;
    bool secret = false;
    std::size_t unsent = 0;
    QList<QPair<qint64, QByteArray>> writes;
    QElapsedTimer clock;
    QStringList stops;
    std::unique_ptr<SendQueue> queue;

    Bench() {
        clock.start();
        queue = std::make_unique<SendQueue>(SendQueue::Rules{
            [this] { return refused; },
            [this] { return secret ? SendQueue::Prompt::Secret : SendQueue::Prompt::None; },
            [this](const QByteArray& b, bool) { writes.append({clock.nsecsElapsed() / 1000, b}); },
            [this] { return unsent; },
        });
        QObject::connect(queue.get(), &SendQueue::stopped, [this](const QString& text) { stops << text; });
    }
    QByteArray all() const {
        QByteArray out;
        for (const auto& w : writes) out += w.second;
        return out;
    }
    SendQueue::Job job(const QByteArray& text, const SendPacing& pacing = {}) {
        SendQueue::Job j;
        j.what = QStringLiteral("test");
        j.bytes = text;
        j.pacing = pacing;
        return j;
    }
};

/// Records what arrives and when; answers as the script says.
class ClockedPeer {
public:
    /// `greeting` is sent first; `slowBytesPerSecond` > 0: reads no faster than that.
    explicit ClockedPeer(QByteArray greeting = {}, int slowBytesPerSecond = 0)
        : m_peer([this, greeting, slowBytesPerSecond](int, conntest::net::SocketHandle s, conntest::ParallelPeer&) {
              ++m_connections;
              if (!greeting.isEmpty()) conntest::MultiPeer::sendAll(s, greeting);
              if (slowBytesPerSecond > 0) {  // otherwise Windows takes many megabytes on behalf of a program that does not read
                  const int small = 64 * 1024;
                  (void)::setsockopt(static_cast<SOCKET>(s), SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&small), sizeof small);
              }
              std::vector<char> buffer(slowBytesPerSecond > 0 ? std::max(512, slowBytesPerSecond / 100) : 65536);
              QElapsedTimer rate;
              rate.start();
              qint64 read = 0;
              while (!m_stop) {
                  if (m_breakOff.exchange(false)) {  // a reset: an orderly close is a normal end, which nobody reconnects
                      const linger hard{1, 0};
                      (void)::setsockopt(static_cast<SOCKET>(s), SOL_SOCKET, SO_LINGER, reinterpret_cast<const char*>(&hard), sizeof hard);
                      return;
                  }
                  {
                      std::lock_guard l(m_mutex);
                      if (!m_say.isEmpty()) {
                          conntest::MultiPeer::sendAll(s, m_say);
                          m_say.clear();
                      }
                  }
                  if (slowBytesPerSecond > 0 && read > rate.elapsed() * slowBytesPerSecond / 1000) {
                      QThread::msleep(1);
                      continue;
                  }
                  auto io = st::ssh::net::IoStatus::Ok;
                  const long n = st::ssh::net::recvSome(s, buffer.data(), buffer.size(), io);
                  if (io == st::ssh::net::IoStatus::Closed || io == st::ssh::net::IoStatus::Error) return;
                  if (n <= 0) {
                      WSAPOLLFD wait{static_cast<SOCKET>(s), POLLRDNORM, 0};  // woken by the byte: a sleep would round its time
                      (void)::WSAPoll(&wait, 1, 5);
                      continue;
                  }
                  read += n;
                  std::lock_guard l(m_mutex);
                  m_total += n;
                  if (m_keep) {
                      m_received.append(buffer.data(), n);
                      m_chunks.append({m_clock.nsecsElapsed() / 1000, QByteArray(buffer.data(), n)});
                  }
              }
          }) {
        m_clock.start();
    }
    ~ClockedPeer() { m_stop = true; }
    [[nodiscard]] int port() const { return m_peer.port(); }
    void say(const QByteArray& text) {
        std::lock_guard l(m_mutex);
        m_say += text;
    }
    void breakOff() { m_breakOff = true; }
    void countOnly() { m_keep = false; }
    [[nodiscard]] int connections() const { return m_connections; }
    QByteArray received() {
        std::lock_guard l(m_mutex);
        return m_received;
    }
    qint64 total() {
        std::lock_guard l(m_mutex);
        return m_total;
    }
    QList<QPair<qint64, QByteArray>> chunks() {
        std::lock_guard l(m_mutex);
        return m_chunks;
    }

private:
    std::atomic<bool> m_stop{false}, m_breakOff{false}, m_keep{true};
    std::atomic<int> m_connections{0};
    std::mutex m_mutex;
    QByteArray m_received, m_say;
    qint64 m_total = 0;
    QList<QPair<qint64, QByteArray>> m_chunks;
    QElapsedTimer m_clock;
    conntest::ParallelPeer m_peer;
};

}  // namespace

class SendQueueTest : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    std::unique_ptr<st::app::Settings> m_settings;
    std::unique_ptr<SessionManager> m_manager;
    std::unique_ptr<MainWindow> m_window;
    int m_counter = 0;

    WorkspaceController& c() { return m_window->controller(); }
    const Workspace& ws() { return c().workspace(); }
    SendQueue* queue(PaneId p) { return c().terminal(p)->sendQueue(); }
    void openWindow() {
        const QString n = QString::number(++m_counter);
        m_settings = std::make_unique<st::app::Settings>(m_dir.filePath(n + QStringLiteral(".ini")));
        auto opened = SessionManager::open(std::filesystem::path(m_dir.filePath(n + QStringLiteral(".db")).toStdWString()),
                                           std::make_shared<st::security::InMemoryCredentialStore>());
        QVERIFY(opened.ok());
        m_manager = std::move(opened).value();
        m_window = std::make_unique<MainWindow>(*m_settings);
        m_window->setDataDirectory(m_dir.path());
        m_window->setSessionManager(m_manager.get());
        m_window->resize(1000, 600);
        m_window->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
        c().locks().setHashForTesting(quickHash);
    }
    PaneId open(int port, const SendPacing& pacing = {}, st::ssh::ReconnectMode reconnect = st::ssh::ReconnectMode::Off) {
        SavedSession s;
        s.name = "device " + std::to_string(++m_counter);
        s.protocol = Protocol::RawTcp;
        s.raw.host = "127.0.0.1";
        s.raw.port = port;
        s.raw.reconnectMode = reconnect;
        s.sendPacing = pacing;
        auto created = m_manager->createSession(s);
        if (!created.ok()) return kNoId;
        m_window->openSavedSession(QString::fromStdString(created.value().id));
        const PaneId p = ws().activePane();
        return QTest::qWaitFor([&] { return c().terminal(p)->status() == PaneStatus::Running; }, 10000) ? p : kNoId;
    }
    void lock(LockScope scope, PaneId pane) {
        LockService& locks = c().locks();
        if (scope == LockScope::Pane) locks.lockPanes({pane}, SecureString("x"), true, {});
        else if (scope == LockScope::Window) locks.lockWindow(m_window->windowId(), SecureString("x"), true, {});
        else locks.lockAll(SecureString("x"), true, {});
    }

private slots:
    void cleanup() {
        m_window.reset();
        m_manager.reset();
        m_settings.reset();
    }

    // --------------------------------------------------------------------------------------------- the queue alone

    void withoutADelayEverythingGoesOutAtOnce() {
        Bench b;
        bool done = false;
        auto j = b.job("one\rtwo\rthree");
        j.done = [&](const SendQueue::Outcome& o) {
            done = true;
            QVERIFY(o.complete);
            QCOMPARE(o.bytes, qint64(13));
            QCOMPARE(o.lines, 2);
        };
        QVERIFY(b.queue->send(std::move(j)));
        QVERIFY(done && !b.queue->busy());
        QCOMPARE(b.writes.size(), 1);  // one write, as before there was a queue
        QCOMPARE(b.all(), QByteArray("one\rtwo\rthree"));
        QVERIFY(b.queue->statusText().isEmpty());
    }

    void aLongTextIsHandedOverInPieces() {
        Bench b;
        QByteArray text;
        while (text.size() < 1000000) text += "a line of text, number " + QByteArray::number(text.size()) + "\r";
        QVERIFY(b.queue->send(b.job(text)));
        QVERIFY(b.queue->busy());
        QTRY_VERIFY(!b.queue->busy());
        QCOMPARE(b.all(), text);
        for (const auto& w : b.writes) QVERIFY(w.second.size() <= SendQueue::kPiece && w.second.endsWith('\r'));
        // Behind a slow connection it waits.
        b.writes.clear();
        b.unsent = SendQueue::kUnsentHigh + 1;
        QVERIFY(b.queue->send(b.job(text)));
        QTest::qWait(100);
        QVERIFY(b.writes.isEmpty());
        QVERIFY(b.queue->statusText().contains(QStringLiteral("slow")));
        b.unsent = 0;
        QTRY_VERIFY(!b.queue->busy());
        QCOMPARE(b.all(), text);
    }

    void charactersAreNeverSplit() {
        Bench b;
        const QByteArray text = QStringLiteral("aä中\U0001F600\r\nz").toUtf8();
        QVERIFY(b.queue->send(b.job(text, pace(1))));
        QTRY_VERIFY(!b.queue->busy());
        QCOMPARE(b.all(), text);
        QCOMPARE(b.writes.size(), 6);  // CR LF is one
        QCOMPARE(b.writes[2].second, QStringLiteral("中").toUtf8());
        // A long text without a line end is cut between characters, too.
        b.writes.clear();
        const QByteArray wide = QStringLiteral("中").repeated(60000).toUtf8();
        QVERIFY(b.queue->send(b.job(wide)));
        QTRY_VERIFY(!b.queue->busy());
        QCOMPARE(b.all(), wide);
        for (const auto& w : b.writes) QCOMPARE(w.second.size() % 3, qsizetype(0));
    }

    void linesWaitForTheirDelay() {
        Bench b;
        QVERIFY(b.queue->send(b.job("one\rtwo\rthree\r", pace(0, 60))));
        QCOMPARE(b.writes.size(), 1);  // the first at once
        QVERIFY(b.queue->statusText().contains(QStringLiteral("1 of 3 lines")));
        QTRY_VERIFY(!b.queue->busy());
        QCOMPARE(b.writes.size(), 3);
        for (int i = 1; i < 3; ++i) QVERIFY2(b.writes[i].first - b.writes[i - 1].first >= 59000, qPrintable(QString::number(b.writes[i].first - b.writes[i - 1].first)));
        // The pause also comes before the next text.
        QVERIFY(b.queue->send(b.job("four\r", pace(0, 60))));
        QCOMPARE(b.writes.size(), 3);
        QTRY_COMPARE(b.writes.size(), 4);
        QVERIFY(b.writes[3].first - b.writes[2].first >= 59000);
    }

    void aLineWaitsForThePrompt() {
        Bench b;
        QVERIFY(b.queue->send(b.job("one\rtwo\rthree\r", pace(0, 0, "router#"))));
        QCOMPARE(b.writes.size(), 1);
        QTest::qWait(100);
        QCOMPARE(b.writes.size(), 1);
        QVERIFY(b.queue->statusText().contains(QStringLiteral("waiting for \"router#\"")));
        b.queue->feed("output\r\nrou");
        b.queue->feed("ter");
        QTest::qWait(30);
        QCOMPARE(b.writes.size(), 1);
        b.queue->feed("#");  // arrives in pieces
        QTRY_COMPARE(b.writes.size(), 2);
        QTest::qWait(50);
        QCOMPARE(b.writes.size(), 2);  // the old prompt is used up
        b.queue->feed("\r\nrouter# ");
        QTRY_COMPARE(b.writes.size(), 3);
        QVERIFY(!b.queue->busy());  // nothing follows the last line, so nothing waits
        QCOMPARE(b.all(), QByteArray("one\rtwo\rthree\r"));
        QVERIFY(b.stops.isEmpty());
    }

    void aPromptThatDoesNotComeStopsIt() {
        Bench b;
        SendQueue::Outcome outcome;
        auto j = b.job("one\rtwo\rthree\r", pace(0, 0, "^[a-z]+[$#] $", true, 150));
        j.done = [&](const SendQueue::Outcome& o) { outcome = o; };
        QVERIFY(b.queue->send(std::move(j)));
        b.queue->feed("host$ ");
        QTRY_COMPARE(b.writes.size(), 2);
        b.queue->feed("something else\r\n");
        QTRY_COMPARE(b.stops.size(), 1);
        QVERIFY2(b.stops[0].contains(QStringLiteral("2 of 3 lines")) && b.stops[0].contains(QStringLiteral("0.15 s")), qPrintable(b.stops[0]));
        QVERIFY(!outcome.complete);
        QCOMPARE(outcome.lines, 2);
        b.queue->feed("host$ ");
        QTest::qWait(60);
        QCOMPARE(b.writes.size(), 2);  // never later
        QCOMPARE(b.queue->statusText(), b.stops[0]);  // stays visible
        b.queue->dismiss();
        QVERIFY(b.queue->statusText().isEmpty());
    }

    void thePromptMayComeDuringTheWrite() {
        Bench b;
        b.queue = std::make_unique<SendQueue>(SendQueue::Rules{
            [] { return std::optional<QString>(); }, [] { return SendQueue::Prompt::None; },
            [&b](const QByteArray& bytes, bool) {
                b.writes.append({0, bytes});
                b.queue->feed(bytes + "\n> ");  // a connection inside this program answers at once
            },
            [] { return std::size_t(0); }});
        QVERIFY(b.queue->send(b.job("a\rb\rc\r", pace(0, 0, "> "))));
        QTRY_VERIFY(!b.queue->busy());
        QCOMPARE(b.all(), QByteArray("a\rb\rc\r"));
    }

    void whatStopsItThrowsTheRestAway() {
        Bench b;
        QList<bool> outcomes;
        for (int i = 0; i < 3; ++i) {
            auto j = b.job("line one\rline two\r", pace(5));
            j.done = [&](const SendQueue::Outcome& o) { outcomes << o.complete; };
            QVERIFY(b.queue->send(std::move(j)));
        }
        QTRY_VERIFY(b.writes.size() >= 4);
        b.refused = QStringLiteral("the session is locked");
        QTRY_COMPARE(b.stops.size(), 1);
        const QByteArray sent = b.all();
        QVERIFY(QByteArray("line one\r").startsWith(sent));
        QCOMPARE(outcomes, QList<bool>({false, false, false}));
        QVERIFY2(b.stops[0].contains(QStringLiteral("2 more text")), qPrintable(b.stops[0]));
        QVERIFY(!b.stops[0].contains(QStringLiteral("line one")));  // never what it was
        b.refused.reset();
        QTest::qWait(80);
        QCOMPARE(b.all(), sent);
        QString why;
        b.refused = QStringLiteral("not connected");
        QVERIFY(!b.queue->send(b.job("x"), &why));
        QCOMPARE(why, QStringLiteral("not connected"));
        QCOMPARE(b.queue->heldBytes(), qint64(0));
    }

    void aPasswordPromptHoldsItBack() {
        Bench b;
        // What the user sends right now may be the answer: its first line goes out, the second waits.
        b.secret = true;
        QVERIFY(b.queue->send(b.job("hunter2\rls\r", pace(0, 10))));
        QCOMPARE(b.writes.size(), 1);
        QTest::qWait(120);
        QCOMPARE(b.writes.size(), 1);
        QVERIFY(b.queue->statusText().contains(QStringLiteral("password")));
        b.secret = false;  // answered
        QTRY_VERIFY(!b.queue->busy());
        QCOMPARE(b.all(), QByteArray("hunter2\rls\r"));
        // For another pane, or behind another text, nothing of it is the answer.
        b.writes.clear();
        b.secret = true;
        auto other = b.job("uptime\r");
        other.answersPrompt = false;
        QVERIFY(b.queue->send(std::move(other)));
        QVERIFY(b.queue->send(b.job("second\r")));
        QTest::qWait(100);
        QVERIFY(b.writes.isEmpty());
        QVERIFY(!b.queue->typed("my password\r"));  // the user answers: not kept
        b.secret = false;
        QTRY_VERIFY(!b.queue->busy());
        QCOMPARE(b.all(), QByteArray("uptime\rsecond\r"));
    }

    void typingNeverLandsInsideALine() {
        Bench b;
        QVERIFY(b.queue->send(b.job("abcdef\rghijkl\r", pace(8))));
        QTRY_VERIFY(b.writes.size() >= 3);
        QVERIFY(b.queue->typed("X"));
        QVERIFY(b.queue->typed("Y"));
        QTRY_VERIFY(!b.queue->busy());
        QCOMPARE(b.all(), QByteArray("abcdef\rXYghijkl\r"));
        // A text without a line end: after its last character.
        b.writes.clear();
        QVERIFY(b.queue->send(b.job("abcdef", pace(8))));
        QTRY_VERIFY(!b.writes.isEmpty());  // until then a key goes before it
        QVERIFY(b.queue->typed("Z"));
        QTRY_VERIFY(!b.queue->busy());
        QCOMPARE(b.all(), QByteArray("abcdefZ"));
        QVERIFY(!b.queue->typed("now"));  // nothing is being sent: at once, by the caller
        // Between lines as well.
        QVERIFY(b.queue->send(b.job("one\rtwo\r", pace(0, 100))));
        QVERIFY(!b.queue->typed("between"));
        // Ctrl+C ends it, and is not kept either.
        QVERIFY(!b.queue->typed("\x03"));
        QVERIFY(!b.queue->busy());
        QCOMPARE(b.stops.size(), 1);
        QVERIFY(b.stops[0].contains(QStringLiteral("Ctrl+C")));
    }

    void tooMuchIsRefused() {
        Bench b;
        for (std::size_t i = 0; i <= SendQueue::kMaxJobs; ++i) QVERIFY(b.queue->send(b.job("x\ry\r", pace(0, 1000))));
        QString why;
        QVERIFY(!b.queue->send(b.job("one more"), &why));
        QVERIFY(!why.isEmpty());
        b.queue->stop(QStringLiteral("enough"));
        QVERIFY(!b.queue->busy());
        QCOMPARE(b.queue->heldBytes(), qint64(0));
    }

    // ------------------------------------------------------------------------------- panes with real connections

    void pasteButtonsAndMacrosAreUnchangedWithoutADelay() {
        openWindow();
        ClockedPeer peer;
        const PaneId p = open(peer.port());
        QVERIFY(p != kNoId);
        QSignalSpy out(c().terminal(p)->session(), &st::terminal::TerminalSession::outputReady);
        c().routePasteInput(p, QStringLiteral("first\r\nsecond\nthird"));
        QCOMPARE(out.count(), 1);
        QCOMPARE(out.at(0).at(0).toByteArray(), QByteArray("first\rsecond\rthird"));
        c().terminal(p)->session()->feedNow("\x1b[?2004h");
        c().routePasteInput(p, QStringLiteral("a\nb"));
        QCOMPARE(out.at(1).at(0).toByteArray(), QByteArray("\x1b[200~a\rb\x1b[201~"));
        QCOMPARE(c().sendButtonText(QStringLiteral("uptime"), true, {p}), 1);
        QCOMPARE(out.at(2).at(0).toByteArray(), QByteArray("uptime\r"));
        Macro m;
        m.name = "m";
        MacroStep text;
        text.kind = MacroStepKind::SendText;
        text.text = "id";
        text.appendEnter = true;
        MacroStep key;
        key.kind = MacroStepKind::SendKey;
        key.text = "Up";
        m.steps = {text, key};
        QCOMPARE(c().runMacro(m, {p}), 1);
        QCOMPARE(out.at(3).at(0).toByteArray(), QByteArray("id\r"));
        QCOMPARE(out.at(4).at(0).toByteArray(), QByteArray("\x1b[A"));
        QTRY_COMPARE(peer.received(), QByteArray("first\rsecond\rthird\x1b[200~a\rb\x1b[201~uptime\rid\r\x1b[A"));
        QVERIFY(!queue(p)->busy());
    }

    // S2 and S3, at the peer.
    void theDelaysArriveAtThePeer_data() {
        QTest::addColumn<int>("character");
        QTest::addColumn<int>("line");
        QTest::newRow("per character") << 10 << 0;
        QTest::newRow("per line") << 0 << 100;
    }
    void theDelaysArriveAtThePeer() {
        QFETCH(int, character);
        QFETCH(int, line);
        openWindow();
        ClockedPeer peer;
        const PaneId p = open(peer.port(), pace(character, line));
        QVERIFY(p != kNoId);
        const QString text = character > 0 ? QStringLiteral("0123456789").repeated(12) : QStringLiteral("interface Gi0/1\n").repeated(12);
        c().routePasteInput(p, text);
        // In an event loop, as in the program: QTRY_ sleeps 10 ms between its looks, and the queue's timer would wait for that.
        QEventLoop loop;
        QTimer look;
        connect(&look, &QTimer::timeout, this, [&] { if (!queue(p)->busy()) loop.quit(); });
        look.start(100);
        QTimer::singleShot(20000, &loop, &QEventLoop::quit);
        loop.exec();
        QVERIFY(!queue(p)->busy());
        const QByteArray expected = QString(text).replace(QLatin1Char('\n'), QLatin1Char('\r')).toUtf8();
        QTRY_COMPARE(peer.received(), expected);
        const auto chunks = peer.chunks();
        // One at a time. The pause is kept where the text is handed over; a sending or receiving thread that the system held up
        // longer than the pause may join two neighbours, which is rare and never more than two.
        const int units = character > 0 ? 120 : 12;
        QVERIFY2(chunks.size() >= units - units / 60, qPrintable(QString::number(chunks.size())));
        const auto longest = std::max_element(chunks.begin(), chunks.end(), [](const auto& x, const auto& y) { return x.second.size() < y.second.size(); });
        QVERIFY2(longest->second.size() <= (character > 0 ? 2 : 16), longest->second.constData());
        std::vector<double> gaps;
        for (int i = 1; i < chunks.size(); ++i) gaps.push_back((chunks[i].first - chunks[i - 1].first) / 1000.0);
        std::sort(gaps.begin(), gaps.end());
        const double mean = std::accumulate(gaps.begin(), gaps.end(), 0.0) / static_cast<double>(gaps.size());
        qInfo("%lld of %d arrived on their own; gaps at the peer: shortest %.2f ms, median %.2f ms, mean %.2f ms, longest %.2f ms", static_cast<long long>(chunks.size()), units, gaps.front(), gaps[gaps.size() / 2], mean, gaps.back());
#ifdef NDEBUG
        // The network stack of the peer can shorten a gap when the one before was long; the pause is kept where it is made.
        QVERIFY2(gaps[gaps.size() / 20] >= (character > 0 ? 9.0 : 99.0), qPrintable(QString::number(gaps[gaps.size() / 20])));
        QVERIFY2(mean <= (character > 0 ? 13.0 : 110.0), qPrintable(QString::number(mean)));
#endif
    }

    // S4: whatever the lock covers, the peer has a beginning of the text and nothing else, for good.
    void aLockInTheMiddleOfALine_data() {
        QTest::addColumn<int>("scope");
        QTest::newRow("pane") << static_cast<int>(LockScope::Pane);
        QTest::newRow("window") << static_cast<int>(LockScope::Window);
        QTest::newRow("all") << static_cast<int>(LockScope::All);
    }
    void aLockInTheMiddleOfALine() {
        QFETCH(int, scope);
        openWindow();
        ClockedPeer peer;
        const PaneId p = open(peer.port(), pace(5));
        QVERIFY(p != kNoId);
        const QByteArray text = "configure terminal and a long line that takes its time\rreload in 5\r";
        c().routePasteInput(p, QString::fromLatin1(text).replace(QLatin1Char('\r'), QLatin1Char('\n')));
        QCOMPARE(c().sendButtonText(QStringLiteral("behind it"), true, {p}), 1);
        QTRY_VERIFY(peer.received().size() > 12);
        QByteArray atLock;
        const auto link = connect(&c(), &WorkspaceController::locksChanged, this, [&] { QVERIFY(!queue(p)->busy()); });
        lock(static_cast<LockScope>(scope), p);
        QTRY_VERIFY(c().isLocked(p));
        disconnect(link);
        QTest::qWait(150);
        atLock = peer.received();
        QVERIFY2(text.startsWith(atLock) && !atLock.contains('\r'), atLock.constData());
        QTest::qWait(400);
        QCOMPARE(peer.received(), atLock);
        c().locks().unlock(static_cast<LockScope>(scope), static_cast<LockScope>(scope) == LockScope::Window ? m_window->windowId() : p, SecureString("x"), {});
        QTRY_VERIFY(!c().isLocked(p));
        QTest::qWait(300);
        QCOMPARE(peer.received(), atLock);  // not after unlocking either
        QVERIFY2(queue(p)->notice().contains(QStringLiteral("locked")), qPrintable(queue(p)->notice()));
        QVERIFY(c().terminal(p)->view()->visibleText().contains(QStringLiteral("Stopped sending")));
        c().routeKeyboardInput(p, "x");
        QTRY_COMPARE(peer.received(), atLock + "x");
    }

    // In the middle of a line and reconnected by hand, or waiting for a prompt and reconnected automatically (an end within
    // two seconds of input counts as the user leaving and is not retried, which is how these connections always worked).
    void nothingSurvivesADisconnect_data() {
        QTest::addColumn<bool>("automatic");
        QTest::newRow("in a line, by hand") << false;
        QTest::newRow("at a prompt, automatic") << true;
    }
    void nothingSurvivesADisconnect() {
        QFETCH(bool, automatic);
        openWindow();
        st::ssh::ReconnectSettings quick;
        quick.initialDelay = std::chrono::milliseconds(50);
        c().setReconnectTiming(quick);
        ClockedPeer peer;
        SendPacing pacing = pace(5);
        if (automatic) {
            pacing = pace(0);
            pacing.prompt = "never-comes";
            pacing.promptTimeoutMs = 30000;
        }
        const PaneId p = open(peer.port(), pacing, automatic ? st::ssh::ReconnectMode::Automatic : st::ssh::ReconnectMode::Off);
        QVERIFY(p != kNoId);
        c().routePasteInput(p, QStringLiteral("first line of it\nsecond line of it\n"));
        QTRY_VERIFY(peer.received().size() > 5);
        if (automatic) QTest::qWait(2300);
        QVERIFY(queue(p)->busy());
        peer.breakOff();
        QTRY_VERIFY(!queue(p)->busy());
        QTRY_VERIFY(c().terminal(p)->view()->visibleText().remove(QRegularExpression(QStringLiteral("\\s"))).contains(QStringLiteral("theconnectionended")));
        if (!automatic) {
            QTRY_COMPARE_WITH_TIMEOUT(c().terminal(p)->status(), PaneStatus::Disconnected, 10000);
            QVERIFY(c().reconnect(p));
        }
        QTRY_COMPARE_WITH_TIMEOUT(peer.connections(), 2, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(c().terminal(p)->status(), PaneStatus::Running, 10000);
        const QByteArray before = peer.received();
        QTest::qWait(400);
        QCOMPARE(peer.received(), before);
        QVERIFY(!queue(p)->busy());
        QVERIFY2(QByteArray("first line of it\rsecond line of it\r").startsWith(before) && before.size() < 35, before.constData());
    }

    void aTransferStopsIt() {
        openWindow();
        ClockedPeer peer;
        const PaneId p = open(peer.port(), pace(0, 100));
        QVERIFY(p != kNoId);
        c().routePasteInput(p, QStringLiteral("a\nb\nc\nd\n"));
        QVERIFY(queue(p)->busy());
        const QString folder = m_dir.filePath(QStringLiteral("in%1").arg(m_counter));
        QVERIFY(QDir().mkpath(folder));
        QVERIFY(c().terminal(p)->transfer()->startReceive(st::xfer::Kind::Zmodem, folder));
        QVERIFY(!queue(p)->busy());
        QVERIFY(queue(p)->notice().contains(QStringLiteral("file transfer")));
        c().terminal(p)->transfer()->cancel();
    }

    void aPasswordPromptInTheMiddle() {
        openWindow();
        ClockedPeer peer;
        const PaneId p = open(peer.port(), pace(0, 60));
        QVERIFY(p != kNoId);
        c().routePasteInput(p, QStringLiteral("sudo reboot\necho done\n"));
        peer.say("\r\n[sudo] password for admin: ");
        QTest::qWait(400);
        QCOMPARE(peer.received(), QByteArray("sudo reboot\r"));
        QVERIFY(queue(p)->statusText().contains(QStringLiteral("password")));
        c().routeKeyboardInput(p, "s");
        c().routeKeyboardInput(p, "\r");
        // The device checks the password: the prompt is still on the line of the cursor. Nothing may be sent yet (it could be asked
        // again), and looking at the prompt must not count as a new question once the answer is there.
        QTest::qWait(300);
        QCOMPARE(peer.received(), QByteArray("sudo reboot\rs\r"));
        peer.say("\r\n$ ");
        QTRY_COMPARE(peer.received(), QByteArray("sudo reboot\rs\recho done\r"));
    }

    // S6: many panes, each with its own pacing, and the window stays alive.
    void severalPanesAtOnce() {
        openWindow();
        std::vector<std::unique_ptr<ClockedPeer>> peers;
        std::vector<PaneId> panes;
        for (int i = 0; i < 10; ++i) {
            peers.push_back(std::make_unique<ClockedPeer>());
            panes.push_back(open(peers.back()->port(), i == 0 ? pace(2) : i == 1 ? pace(0, 30) : SendPacing{}));
            QVERIFY(panes.back() != kNoId);
        }
        QString big;
        while (big.size() < 1024 * 1024) big += QStringLiteral("the quick brown fox jumps over the lazy dog %1\n").arg(big.size());
        qint64 longest = 0;
        QElapsedTimer beat;
        QTimer ticks;
        ticks.setInterval(2);
        connect(&ticks, &QTimer::timeout, this, [&] { longest = std::max(longest, beat.restart()); });
        beat.start();
        ticks.start();
        c().routePasteInput(panes[0], QStringLiteral("slow pane\n"));
        c().routePasteInput(panes[1], QStringLiteral("a\nb\nc\n"));
        for (int i = 2; i < 10; ++i) {
            c().routePasteInput(panes[static_cast<std::size_t>(i)], big);
            QCoreApplication::processEvents();
        }
        const QByteArray expected = QString(big).replace(QLatin1Char('\n'), QLatin1Char('\r')).toUtf8();
        for (std::size_t i = 2; i < 10; ++i) QTRY_COMPARE_WITH_TIMEOUT(peers[i]->total(), qint64(expected.size()), 60000);
        ticks.stop();
        for (std::size_t i = 2; i < 10; ++i) QVERIFY(peers[i]->received() == expected);
        QTRY_COMPARE(peers[0]->received(), QByteArray("slow pane\r"));
        QTRY_COMPARE(peers[1]->received(), QByteArray("a\rb\rc\r"));
        qInfo("10 panes, 8 of them 1 MB each: longest gap of the event loop %lld ms", longest);
#ifdef NDEBUG
        QVERIFY2(longest <= 50, qPrintable(QString::number(longest)));
#endif
    }

    // S5: what waits for a connection that takes 1 MB a second. The text itself is held once; the connection never has more than
    // a few hundred kilobytes of it, and what was sent is not held any longer than the text.
    void aSlowPeerDoesNotFillTheMemory() {
        openWindow();
        ClockedPeer peer({}, 1024 * 1024);
        peer.countOnly();
        const PaneId p = open(peer.port());
        QVERIFY(p != kNoId);
        const QByteArray line = QByteArray(79, 'x') + '\n';
        const QByteArray text = line.repeated(20 * 1024 * 1024 / line.size());
        c().routePasteInput(p, QString::fromLatin1(text));
        std::size_t most = 0;
        qint64 held = 0;
        QEventLoop loop;
        QTimer look;
        connect(&look, &QTimer::timeout, this, [&] {
            most = std::max(most, c().terminal(p)->transport()->pendingWrite());
            held = std::max(held, queue(p)->heldBytes());
            if (!queue(p)->busy()) loop.quit();
        });
        look.start(1);
        QElapsedTimer t;
        t.start();
        QTimer::singleShot(120000, &loop, &QEventLoop::quit);
        loop.exec();
        QVERIFY(!queue(p)->busy());
        qInfo("20 MB to a peer that reads 1 MB/s: queued in %lld ms, at most %lld KB waiting in the connection, %lld bytes of the text held (it has %lld)", t.elapsed(),
              static_cast<long long>(most / 1024), held, static_cast<long long>(text.size()));
        QVERIFY2(t.elapsed() > 8000, qPrintable(QString::number(t.elapsed())));  // it really had to wait
        QVERIFY2(most <= 1024 * 1024, qPrintable(QString::number(most)));
        QVERIFY(held <= text.size());
        QTRY_COMPARE_WITH_TIMEOUT(peer.total(), static_cast<qint64>(text.size()), 60000);
        QCOMPARE(queue(p)->heldBytes(), qint64(0));
    }

    // S4 behind a slow connection: what the connection has not sent yet does not go out either, whether the queue still had some of
    // the text or had handed over all of it.
    void whatTheConnectionStillHoldsIsDiscarded_data() {
        QTest::addColumn<int>("kilobytes");
        QTest::addColumn<bool>("byLock");
        QTest::newRow("a long text, lock") << 4096 << true;
        QTest::newRow("a long text, cancel") << 4096 << false;
        QTest::newRow("all handed over, lock") << 200 << true;
        QTest::newRow("all handed over, cancel") << 200 << false;
    }
    void whatTheConnectionStillHoldsIsDiscarded() {
        QFETCH(int, kilobytes);
        QFETCH(bool, byLock);
        openWindow();
        ClockedPeer peer;
        peer.countOnly();
        const PaneId p = open(peer.port());
        QVERIFY(p != kNoId);
        c().terminal(p)->streamTransport()->setWriteLimitForTesting(50 * 1024);  // bytes a second, as a slow line takes them
        const QByteArray text = (QByteArray(79, 'x') + '\n').repeated(kilobytes * 1024 / 80);
        c().routePasteInput(p, QString::fromLatin1(text));
        QTRY_VERIFY(peer.total() > 0);
        QVERIFY(queue(p)->busy());
        if (byLock) {
            lock(LockScope::Pane, p);
            QTRY_VERIFY(c().isLocked(p));
        } else {
            queue(p)->stop(QStringLiteral("you cancelled it"));
        }
        QVERIFY(!queue(p)->busy());
        const qint64 then = peer.total();
        QTest::qWait(800);
        QVERIFY2(peer.total() - then <= 8 * 1024, qPrintable(QString::number(peer.total() - then)));  // what was on its way
        QCOMPARE(c().terminal(p)->transport()->pendingWrite(), std::size_t(0));
        QVERIFY2(queue(p)->notice().contains(QStringLiteral("discarded")), qPrintable(queue(p)->notice()));
        if (byLock) return;
        const qint64 before = peer.total();
        c().routeKeyboardInput(p, "k");  // the connection goes on
        QTRY_COMPARE(peer.total(), before + 1);
    }

    void theBarShowsProgressAndCancels() {
        openWindow();
        ClockedPeer peer;
        const PaneId p = open(peer.port(), pace(0, 200));
        QVERIFY(p != kNoId);
        c().routePasteInput(p, QStringLiteral("a\nb\nc\nd\ne\n"));
        auto* bar = m_window->workspaceView()->frameFor(p)->findChild<QWidget*>(QStringLiteral("sendBar"));
        QVERIFY(bar != nullptr);
        QTRY_VERIFY(bar->isVisible());
        auto* text = bar->findChild<QLabel*>();
        QTRY_VERIFY2(text->text().contains(QStringLiteral("of 5 lines")), qPrintable(text->text()));
        auto* cancel = bar->findChild<QPushButton*>(QStringLiteral("sendCancel"));
        QVERIFY(cancel != nullptr && cancel->isVisible());
        cancel->click();
        QVERIFY(!queue(p)->busy());
        const QByteArray then = peer.received();
        QTest::qWait(500);
        QVERIFY(peer.received().size() <= then.size() + 2);
        QVERIFY(bar->isVisible() && text->text().contains(QStringLiteral("discarded")));
        cancel->click();  // now it closes the message
        QVERIFY(!bar->isVisible());
    }
};

QTEST_MAIN(SendQueueTest)
#include "test_send_queue.moc"
