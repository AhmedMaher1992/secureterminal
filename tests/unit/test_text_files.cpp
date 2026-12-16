// Phase 16 part 5: text files as input and output, and anti-idle (docs/terminal/text-files.md, docs/terminal/anti-idle.md). What is sent is
// compared at the peer, what is received in the file.
#include <winsock2.h>  // before windows.h

#include <windows.h>

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCryptographicHash>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QtTest>
#include <atomic>
#include <filesystem>
#include <mutex>

#include "app/Settings.h"
#include "conn_fixture.h"
#include "platform/windows/BlockingIo.h"
#include "platform/windows/PrivateFile.h"
#include "security/InMemoryCredentialStore.h"
#include "sessions/BulkEdit.h"
#include "sessions/Escapes.h"
#include "sessions/Portability.h"
#include "sessions/SessionManager.h"
#include "terminal/TerminalSession.h"
#include "ui/ActiveTerminal.h"
#include "ui/AntiIdleEditor.h"
#include "ui/LockService.h"
#include "ui/MainWindow.h"
#include "ui/SendPacingEditor.h"
#include "ui/SendQueue.h"
#include "ui/TerminalTransfer.h"
#include "ui/TextFileDialogs.h"
#include "ui/TextFileIo.h"
#include "ui/WorkspaceController.h"
#include "ui/WorkspaceView.h"

using namespace st::ui;
using namespace st::workspace;
using namespace st::sessions;
using st::security::SecureString;

namespace {

/// Says what it is told to and keeps what it gets.
class Peer {
public:
    Peer()
        : m_peer([this](int, conntest::net::SocketHandle s, conntest::ParallelPeer&) {
              ++m_connections;
              conntest::MultiPeer::sendAll(s, "$ ");
              std::vector<char> buffer(256 * 1024);
              while (!m_stop) {
                  QByteArray say;
                  {
                      std::lock_guard l(m_mutex);
                      say.swap(m_say);
                  }
                  for (qsizetype at = 0; at < say.size() && !m_stop; at += 65536) conntest::MultiPeer::sendAll(s, say.mid(at, 65536));
                  if (m_hangUp.exchange(false)) return;
                  auto io = st::ssh::net::IoStatus::Ok;
                  const long n = st::ssh::net::recvSome(s, buffer.data(), buffer.size(), io);
                  if (io == st::ssh::net::IoStatus::Closed || io == st::ssh::net::IoStatus::Error) return;
                  if (n <= 0) {
                      QThread::msleep(1);
                      continue;
                  }
                  std::lock_guard l(m_mutex);
                  m_total += n;
                  m_received.append(buffer.data(), n);
                  m_lastAt = m_clock.elapsed();
              }
          }) {
        m_clock.start();
    }
    ~Peer() { m_stop = true; }
    [[nodiscard]] int port() const { return m_peer.port(); }
    void say(const QByteArray& text) {
        std::lock_guard l(m_mutex);
        m_say += text;
    }
    void hangUp() { m_hangUp = true; }
    QByteArray take() {
        std::lock_guard l(m_mutex);
        return std::exchange(m_received, {});
    }
    QByteArray received() {
        std::lock_guard l(m_mutex);
        return m_received;
    }
    qint64 total() {
        std::lock_guard l(m_mutex);
        return m_total;
    }
    qint64 lastAt() {
        std::lock_guard l(m_mutex);
        return m_lastAt;
    }
    qint64 now() const { return m_clock.elapsed(); }

private:
    std::atomic<bool> m_stop{false}, m_hangUp{false};
    std::atomic<int> m_connections{0};
    std::mutex m_mutex;
    QByteArray m_received, m_say;
    qint64 m_total = 0, m_lastAt = 0;
    QElapsedTimer m_clock;
    conntest::ParallelPeer m_peer;
};

/// The longest time the event loop was away.
class LoopGap {
public:
    LoopGap() {
        m_clock.start();
        m_timer.setTimerType(Qt::PreciseTimer);
        QObject::connect(&m_timer, &QTimer::timeout, [this] {
            m_longest = std::max(m_longest, m_clock.restart());
        });
        m_timer.start(2);
    }
    [[nodiscard]] qint64 longest() const { return m_longest; }

private:
    QTimer m_timer;
    QElapsedTimer m_clock;
    qint64 m_longest = 0;
};

/// What a Telnet server hands to its program: options and their parameters are gone, 255 255 is one 255, CR NUL is CR.
QByteArray withoutTelnet(const QByteArray& in) {
    QByteArray out;
    out.reserve(in.size());
    for (qsizetype i = 0; i < in.size(); ++i) {
        const auto c = static_cast<unsigned char>(in[i]);
        if (c != 255 || i + 1 >= in.size()) {
            out += in[i];
            if (c == '\r' && i + 1 < in.size() && in[i + 1] == '\0') ++i;  // a CR that is not a line end is CR NUL, unless both sides agreed on binary
            continue;
        }
        const auto command = static_cast<unsigned char>(in[++i]);
        if (command == 255) out += '\xff';
        else if (command >= 251 && command <= 254) ++i;
        else if (command == 250) i = in.indexOf("\xff\xf0", i) + 1;
    }
    return out;
}

QByteArray hashOf(const QByteArray& b) { return QCryptographicHash::hash(b, QCryptographicHash::Sha256).toHex(); }

}  // namespace

class TextFilesTest : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    std::unique_ptr<st::app::Settings> m_settings;
    std::unique_ptr<SessionManager> m_manager;
    std::unique_ptr<MainWindow> m_window;
    int m_counter = 0;

    WorkspaceController& c() { return m_window->controller(); }
    const Workspace& ws() { return c().workspace(); }
    SendQueue* queue(PaneId p) { return c().terminal(p)->sendQueue(); }
    PaneId open(int port, const std::function<void(SavedSession&)>& change = {}) {
        SavedSession s;
        s.name = "device " + std::to_string(++m_counter);
        s.protocol = Protocol::RawTcp;
        s.raw.host = "127.0.0.1";
        s.raw.port = port;
        if (change) change(s);
        auto made = m_manager->createSession(s);
        if (!made.ok()) {
            qWarning("%s", made.error().message.c_str());
            return kNoId;
        }
        m_window->openSavedSession(QString::fromStdString(made.value().id));
        const PaneId p = ws().activePane();
        const bool up = QTest::qWaitFor([&] { return c().terminal(p)->status() == PaneStatus::Running && c().terminal(p)->view()->visibleText().contains(QLatin1Char('$')); }, 10000);
        return up ? p : kNoId;
    }
    QString file(const QString& name, const QByteArray& content) {
        const QString path = m_dir.filePath(QString::number(++m_counter) + name);
        QFile f(path);
        return f.open(QIODevice::WriteOnly) && f.write(content) == content.size() ? path : QString();
    }
    static QByteArray read(const QString& path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("?");
    }
    static FileSendOptions how(FileLineEnd end = FileLineEnd::Enter, bool binary = false) {
        FileSendOptions o;
        o.lineEnd = end;
        o.binary = binary;
        return o;
    }

private slots:
    void init() {
        const QString n = QString::number(++m_counter);
        m_settings = std::make_unique<st::app::Settings>(m_dir.filePath(n + QStringLiteral(".ini")));
        auto opened = SessionManager::open(std::filesystem::path(m_dir.filePath(n + QStringLiteral(".db")).toStdWString()), std::make_shared<st::security::InMemoryCredentialStore>());
        QVERIFY(opened.ok());
        m_manager = std::move(opened).value();
        m_window = std::make_unique<MainWindow>(*m_settings);
        m_window->setDataDirectory(m_dir.path());
        m_window->setSessionManager(m_manager.get());
        m_window->resize(1000, 600);
        m_window->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
        c().locks().setHashForTesting([](std::string_view password, const std::vector<std::uint8_t>&) { return std::vector<std::uint8_t>(password.begin(), password.end()); });
    }
    void cleanup() {
        m_window.reset();
        m_manager.reset();
        m_settings.reset();
    }

    // ---------------------------------------------------------------------------------------------------- escapes

    void escapesAreExact_data() {
        QTest::addColumn<QByteArray>("text");
        QTest::addColumn<QByteArray>("bytes");
        QTest::addColumn<int>("errorAt");
        QTest::newRow("plain") << QByteArray("ls -l") << QByteArray("ls -l") << -1;
        QTest::newRow("all") << QByteArray(R"(\r\n\t\b\e\\)") << QByteArray("\r\n\t\b\x1b\\") << -1;
        QTest::newRow("bytes") << QByteArray(R"(\x00\xfF)") << QByteArray("\x00\xff", 2) << -1;
        QTest::newRow("character") << QByteArray(R"(\u00e4\u0628\u20AC)") << QByteArray("\xc3\xa4\xd8\xa8\xe2\x82\xac") << -1;
        QTest::newRow("arabic text") << QByteArray("\xd8\xa8") << QByteArray("\xd8\xa8") << -1;
        QTest::newRow("unknown") << QByteArray(R"(ab\q)") << QByteArray() << 2;
        QTest::newRow("at the end") << QByteArray(R"(ab\)") << QByteArray() << 2;
        QTest::newRow("short") << QByteArray(R"(\x1)") << QByteArray() << 0;
        QTest::newRow("not a digit") << QByteArray(R"(\x1g)") << QByteArray() << 0;
        QTest::newRow("half") << QByteArray(R"(\ud83d\ude00)") << QByteArray() << 0;
        QTest::newRow("control") << QByteArray("a\rb") << QByteArray() << 1;
    }
    void escapesAreExact() {
        QFETCH(QByteArray, text);
        QFETCH(QByteArray, bytes);
        QFETCH(int, errorAt);
        const auto r = unescape(text.toStdString());
        if (errorAt >= 0) {
            QVERIFY(!r.bytes);
            QVERIFY(!r.error.empty());
            QCOMPARE(static_cast<int>(r.position), errorAt);
            return;
        }
        QVERIFY2(r.bytes.has_value(), r.error.c_str());
        QCOMPARE(QByteArray::fromStdString(*r.bytes), bytes);
        QCOMPARE(unescape(escape(*r.bytes)).bytes, r.bytes);
    }

    // ---------------------------------------------------------------------------------------------------- sending

    void lineEndsAreConverted_data() {
        QTest::addColumn<int>("end");
        QTest::addColumn<QByteArray>("expected");
        QTest::newRow("enter") << static_cast<int>(FileLineEnd::Enter) << QByteArray("a\rb\rc\r\rd");
        QTest::newRow("crlf") << static_cast<int>(FileLineEnd::CrLf) << QByteArray("a\r\nb\r\nc\r\n\r\nd");
        QTest::newRow("lf") << static_cast<int>(FileLineEnd::Lf) << QByteArray("a\nb\nc\n\nd");
        QTest::newRow("as they are") << static_cast<int>(FileLineEnd::AsInFile) << QByteArray("a\r\nb\nc\r\rd");
    }
    void lineEndsAreConverted() {
        QFETCH(int, end);
        QFETCH(QByteArray, expected);
        Peer peer;
        const PaneId p = open(peer.port());
        QVERIFY(p != kNoId);
        // With a byte-order mark, which is not sent.
        QVERIFY(c().sendFile(p, file(QStringLiteral("ends.txt"), "\xef\xbb\xbf" "a\r\nb\nc\r\rd"), how(static_cast<FileLineEnd>(end))));
        QTRY_VERIFY(!queue(p)->busy());
        QTRY_COMPARE(peer.received(), expected);
    }

    // A CR at the end of one block and its LF at the beginning of the next are one line end.
    void aLineEndAcrossBlocks() {
        Peer peer;
        const PaneId p = open(peer.port());
        QVERIFY(p != kNoId);
        const QByteArray first(FileSource::kBlock - 1, 'x');
        QVERIFY(c().sendFile(p, file(QStringLiteral("split.txt"), first + "\r\nend"), how()));
        QTRY_COMPARE(peer.received(), first + "\rend");
    }

    void fileWithPacing() {
        Peer peer;
        const PaneId p = open(peer.port());
        QVERIFY(p != kNoId);
        auto o = how();
        o.pacing.lineDelayMs = 60;
        QElapsedTimer t;
        t.start();
        QVERIFY(c().sendFile(p, file(QStringLiteral("cfg.txt"), "one\ntwo\nthree\nfour\n"), o));
        QTRY_VERIFY(peer.received().contains("one\r"));
        QVERIFY(!peer.received().contains("four"));
        QTRY_COMPARE(peer.received(), QByteArray("one\rtwo\rthree\rfour\r"));
        QVERIFY(t.elapsed() >= 170);
        // Cancelled in the middle: nothing more comes.
        (void)peer.take();
        QVERIFY(c().sendFile(p, file(QStringLiteral("cfg2.txt"), "one\ntwo\nthree\nfour\n"), o));
        QTRY_VERIFY(peer.received().contains("two\r"));
        queue(p)->stop(QStringLiteral("test"));
        const QByteArray before = peer.received();
        QTest::qWait(250);
        QCOMPARE(peer.received(), before);
    }

    // F2
    void everyByteOfABinaryFileArrives_data() {
        QTest::addColumn<bool>("telnet");
        QTest::newRow("raw TCP") << false;
        QTest::newRow("Telnet") << true;
    }
    void everyByteOfABinaryFileArrives() {
        QFETCH(bool, telnet);
        Peer peer;
        const PaneId p = open(peer.port(), [&](SavedSession& s) {
            if (!telnet) return;
            s.protocol = Protocol::Telnet;
            s.telnet.host = "127.0.0.1";
            s.telnet.port = peer.port();
        });
        QVERIFY(p != kNoId);
        QByteArray content(20 * 1024 * 1024, Qt::Uninitialized);
        for (qsizetype i = 0; i < content.size(); ++i) content[i] = static_cast<char>((i * 31 + i / 256) & 0xFF);
        LoopGap gap;
        QVERIFY(c().sendFile(p, file(QStringLiteral("image.bin"), content), how(FileLineEnd::Enter, true)));
        QTRY_VERIFY_WITH_TIMEOUT(!queue(p)->busy(), 60000);
        const qint64 expected = content.size() + (telnet ? content.count('\xff') + content.count('\r') : 0);  // 255 is doubled, CR is followed by NUL
        QTRY_VERIFY_WITH_TIMEOUT(peer.total() >= expected, 60000);
        QTest::qWait(100);
        const QByteArray got = telnet ? withoutTelnet(peer.received()) : peer.received();
        QCOMPARE(got.size(), content.size());
        QCOMPARE(hashOf(got), hashOf(content));
        qInfo("20 MB binary: longest gap of the event loop %lld ms", gap.longest());
    }

    // F1
    void aLargeTextFileKeepsTheWindowAlive() {
        Peer peer;
        const PaneId p = open(peer.port());
        QVERIFY(p != kNoId);
        const QByteArray line = QByteArray("0123456789").repeated(9) + "abcdefgh\n";  // 99 bytes
        const int lines = 1060000;                                                     // 100 MB
        const QString path = m_dir.filePath(QStringLiteral("large.txt"));
        {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            const QByteArray block = line.repeated(1000);
            for (int i = 0; i < lines / 1000; ++i) QCOMPARE(f.write(block), block.size());
        }
        LoopGap gap;
        qint64 held = 0;
        QVERIFY(c().sendFile(p, path, how()));
        QElapsedTimer t;
        t.start();
        while (queue(p)->busy() && t.elapsed() < 120000) {
            QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 5);
            held = std::max(held, queue(p)->heldBytes());
        }
        QVERIFY(!queue(p)->busy());
        QTRY_COMPARE_WITH_TIMEOUT(peer.total(), static_cast<qint64>(line.size()) * lines, 60000);
        qInfo("100 MB of text in %lld ms: longest gap of the event loop %lld ms, at most %lld bytes in the queue and %lld ahead of it", t.elapsed(), gap.longest(), held,
              static_cast<qint64>(FileSource::kBlock * FileSource::kBlocks));
        QVERIFY(held + static_cast<qint64>(FileSource::kBlock * FileSource::kBlocks) <= 2 * 1024 * 1024);
#ifdef NDEBUG
        QVERIFY2(gap.longest() <= 50, qPrintable(QString::number(gap.longest())));
#endif
    }

    void problemsAreSaid() {
        Peer peer;
        const PaneId p = open(peer.port());
        QVERIFY(p != kNoId);
        QVERIFY(c().sendFile(p, m_dir.filePath(QStringLiteral("not there.txt")), how()));
        QTRY_VERIFY(!queue(p)->busy());
        QVERIFY2(queue(p)->notice().contains(QStringLiteral("cannot be read")), qPrintable(queue(p)->notice()));
        // Bytes have no line to wait behind, so they do not start at a password prompt; a text file waits.
        peer.say("\r\nPassword: ");
        QTRY_VERIFY(c().terminal(p)->view()->visibleText().contains(QStringLiteral("Password:")));
        QVERIFY(!c().sendFile(p, file(QStringLiteral("b.bin"), "bytes"), how(FileLineEnd::Enter, true)));
        QVERIFY(c().sendFile(p, file(QStringLiteral("t.txt"), "text\n"), how()));
        QTest::qWait(250);
        QVERIFY(peer.received().isEmpty());
        c().routeKeyboardInput(p, "pw\r");
        peer.say("\r\n$ ");
        QTRY_COMPARE(peer.received(), QByteArray("pw\rtext\r"));
        // Locked: refused, and the file that is being sent stops.
        auto slow = how();
        slow.pacing.lineDelayMs = 100;
        QVERIFY(c().sendFile(p, file(QStringLiteral("l.txt"), "1\n2\n3\n4\n5\n6\n"), slow));
        c().locks().lockPanes({p}, SecureString("x"), true, {});
        QTRY_VERIFY(c().isLocked(p));
        QVERIFY(!queue(p)->busy());
        (void)peer.take();
        QVERIFY(!c().sendFile(p, file(QStringLiteral("m.txt"), "locked\n"), how()));
        QVERIFY(!c().startCapture(p, m_dir.filePath(QStringLiteral("locked.txt")), true));
        QTest::qWait(250);
        QVERIFY(peer.received().isEmpty());
    }

    void thePreviewComesFirst() {
        SendFileDialog text(file(QStringLiteral("p.txt"), "first\nsecond\n" + QByteArray("more\n").repeated(40)), QStringLiteral("switch"), how());
        QVERIFY(!text.sendButton()->isEnabled() && !text.sendButton()->isDefault());
        QTRY_VERIFY(text.sendButton()->isEnabled());
        QVERIFY(text.preview()->toPlainText().startsWith(QStringLiteral("first\nsecond\n")));
        QCOMPARE(text.preview()->toPlainText().split(QLatin1Char('\n')).size(), 21);
        QVERIFY(text.size()->text().contains(QStringLiteral("213")));
        QVERIFY(text.advice()->isHidden());
        text.lineEnd()->setCurrentIndex(1);
        text.pacing()->lineDelay()->setValue(120);
        QCOMPARE(text.options().lineEnd, FileLineEnd::CrLf);
        QCOMPARE(text.options().pacing.lineDelayMs, 120);
        SendFileDialog bytes(file(QStringLiteral("p.bin"), QByteArray("\x00\x01\x02\x03", 4)), QStringLiteral("switch"), how());
        QTRY_VERIFY(!bytes.advice()->isHidden());
        QCOMPARE(bytes.preview()->toPlainText(), QStringLiteral("00 01 02 03"));
        SendFileDialog none(m_dir.filePath(QStringLiteral("none")), QStringLiteral("switch"), how());
        QTRY_VERIFY(!none.advice()->isHidden());
        QVERIFY(!none.sendButton()->isEnabled());
    }

    // The end does not wait for a read that hangs.
    void aHangingReadIsCancelled() {
        const std::wstring name = L"\\\\.\\pipe\\securet-test-" + std::to_wstring(QCoreApplication::applicationPid());
        HANDLE server = ::CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE, 1, 4096, 4096, 0, nullptr);
        QVERIFY(server != INVALID_HANDLE_VALUE);
        st::platform::win::IoThreadEnd end;
        std::atomic<bool> reading{false};
        std::thread reader([&] {
            HANDLE h = ::CreateFileW(name.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            char byte = 0;
            DWORD n = 0;
            reading = true;
            (void)::ReadFile(h, &byte, 1, &n, nullptr);  // nobody writes
            ::CloseHandle(h);
            end.finished();
        });
        QTRY_VERIFY(reading);
        QTest::qWait(50);
        QElapsedTimer t;
        t.start();
        end.joinCancellingIo(reader);
        QVERIFY2(t.elapsed() < 1000, qPrintable(QString::number(t.elapsed())));
        ::CloseHandle(server);
    }

    // -------------------------------------------------------------------------------------------------- receiving

    void theOutputIsInTheFile() {
        Peer peer;
        const PaneId p = open(peer.port());
        QVERIFY(p != kNoId);
        const QString plain = m_dir.filePath(QStringLiteral("plain.txt"));
        QVERIFY(c().startCapture(p, plain, true));
        QVERIFY(!c().startCapture(p, m_dir.filePath(QStringLiteral("second.txt")), true));  // one at a time
        PaneFrame* frame = nullptr;
        for (auto* f : m_window->findChildren<PaneFrame*>()) {
            if (f->paneId() == p) frame = f;
        }
        QVERIFY(frame != nullptr);
        QTRY_VERIFY(frame->captureBar()->isVisible());
        peer.say("\x1b[31mred\x1b[0m and \xc3\xa4\r\nline two\r\n");
        QTRY_VERIFY(c().terminal(p)->view()->visibleText().contains(QStringLiteral("line two")));
        c().terminal(p)->note(QStringLiteral("the program's own words"), 33);
        QVERIFY(!QFileInfo::exists(plain));  // not before it is complete
        frame->captureStop()->click();
        QTRY_VERIFY(!c().terminal(p)->capturing());
        QCOMPARE(read(plain), QByteArray("red and \xc3\xa4\r\nline two\r\n"));
        QVERIFY(!frame->captureBar()->isVisible());
        // Byte for byte, and over an existing file, whose access rights it keeps.
        const QString raw = m_dir.filePath(QStringLiteral("raw.txt"));
        QCOMPARE(st::platform::win::writeNewFile(QDir::toNativeSeparators(raw).toStdWString(), "old", st::platform::win::NewFileAccess::UserOnly).has_value(), false);
        QVERIFY(c().startCapture(p, raw, false));
        peer.say("\x1b[32mgreen\x1b[0m\r\n");
        QTRY_VERIFY(c().terminal(p)->view()->visibleText().contains(QStringLiteral("green")));
        QCOMPARE(read(raw), QByteArray("old"));
        c().stopCapture(p);
        QTRY_VERIFY(!c().terminal(p)->capturing());
        QCOMPARE(read(raw), QByteArray("\x1b[32mgreen\x1b[0m\r\n"));
        std::string why;
        QVERIFY2(st::platform::win::isUserOnlyFile(QDir::toNativeSeparators(raw).toStdWString(), &why), why.c_str());
        QCOMPARE(QDir(m_dir.path()).entryList({QStringLiteral("*.stpart")}, QDir::Files | QDir::Hidden).size(), 0);
    }

    void itEndsWithTheConnectionAndGoesOnWhileLocked() {
        Peer peer;
        const PaneId p = open(peer.port());
        QVERIFY(p != kNoId);
        const QString path = m_dir.filePath(QStringLiteral("ended.txt"));
        QVERIFY(c().startCapture(p, path, true));
        c().locks().lockPanes({p}, SecureString("x"), true, {});
        QTRY_VERIFY(c().isLocked(p));
        peer.say("while locked\r\n");
        c().stopCapture(p);  // refused
        QTest::qWait(200);
        QVERIFY(c().terminal(p)->capturing());
        peer.hangUp();
        QTRY_VERIFY(!c().terminal(p)->capturing());
        QCOMPARE(read(path), QByteArray("while locked\r\n"));
        QVERIFY2(c().terminal(p)->captureText().contains(QStringLiteral("connection ended")), qPrintable(c().terminal(p)->captureText()));
    }

    void aClosedPaneFinishesItsFile() {
        Peer peer;
        const PaneId p = open(peer.port());
        QVERIFY(p != kNoId);
        const QString path = m_dir.filePath(QStringLiteral("closed.txt"));
        QVERIFY(c().startCapture(p, path, true));
        peer.say("last words\r\n");
        QTRY_VERIFY(c().terminal(p)->view()->visibleText().contains(QStringLiteral("last words")));
        c().closePane(p);
        QTRY_COMPARE(read(path), QByteArray("last words\r\n"));
    }

    void aFolderThatCannotBeWrittenIsSaid() {
        Peer peer;
        const PaneId p = open(peer.port());
        QVERIFY(p != kNoId);
        QVERIFY(c().startCapture(p, m_dir.filePath(QStringLiteral("no/such/folder/x.txt")), true));
        QTRY_VERIFY(!c().terminal(p)->capturing());
        QVERIFY2(c().terminal(p)->captureText().contains(QStringLiteral("cannot be created")), qPrintable(c().terminal(p)->captureText()));
        c().terminal(p)->dismissCapture();
        QVERIFY(c().terminal(p)->captureText().isEmpty());
    }

    // F3
    void aFloodIsComplete() {
        Peer peer;
        const PaneId p = open(peer.port());
        QVERIFY(p != kNoId);
        const QByteArray line = QByteArray("0123456789").repeated(9) + "abcdefgh\r\n";
        const int lines = 1000000;
        const QString path = m_dir.filePath(QStringLiteral("flood.txt"));
        QVERIFY(c().startCapture(p, path, false));
        LoopGap gap;
        QElapsedTimer t;
        t.start();
        peer.say(line.repeated(lines));
        const qint64 expected = static_cast<qint64>(line.size()) * lines;
        QTRY_VERIFY_WITH_TIMEOUT(c().terminal(p)->session()->receivedBytes() >= static_cast<quint64>(expected), 240000);
        c().stopCapture(p);
        QTRY_VERIFY_WITH_TIMEOUT(!c().terminal(p)->capturing(), 60000);
        qInfo("100 MB received in %lld ms: longest gap of the event loop %lld ms", t.elapsed(), gap.longest());
        QVERIFY2(c().terminal(p)->captureText().isEmpty(), qPrintable(c().terminal(p)->captureText()));
        QCOMPARE(QFileInfo(path).size(), expected);
        QCOMPARE(hashOf(read(path)), hashOf(line.repeated(lines)));
#ifdef NDEBUG
        QVERIFY2(gap.longest() <= 50, qPrintable(QString::number(gap.longest())));
#endif
    }

    void theReceiveDialogAsksBeforeReplacing() {
        const QString path = file(QStringLiteral("exists.txt"), "old");
        ReceiveFileDialog dialog(path, QStringLiteral("switch"), m_window.get());
        dialog.show();
        int asked = 0;
        const auto answer = [&](QMessageBox::StandardButton b) {
            QTimer::singleShot(0, this, [&, b] {
                if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                    ++asked;
                    box->button(b)->click();
                }
            });
        };
        answer(QMessageBox::No);
        dialog.receiveButton()->click();
        QCOMPARE(asked, 1);
        QVERIFY(dialog.isVisible());
        answer(QMessageBox::Yes);
        dialog.receiveButton()->click();
        QCOMPARE(asked, 2);
        QCOMPARE(dialog.result(), static_cast<int>(QDialog::Accepted));
        QCOMPARE(dialog.path(), QDir::cleanPath(path));
        QVERIFY(dialog.plainText());
        ReceiveFileDialog relative(QStringLiteral("x.txt"), QStringLiteral("switch"), m_window.get());
        relative.show();
        answer(QMessageBox::Ok);
        relative.receiveButton()->click();
        QCOMPARE(asked, 3);
        QVERIFY(relative.isVisible());
    }

    // -------------------------------------------------------------------------------------------------- anti-idle

    void aTextIsSentWhenNothingElseWas() {
        Peer peer;
        const PaneId p = open(peer.port());
        QVERIFY(p != kNoId);
        ActiveTerminal* t = c().terminal(p);
        QTest::qWait(1300);
        QVERIFY(peer.received().isEmpty());  // off by default
        AntiIdle idle;
        idle.enabled = true;
        idle.seconds = 1;  // shorter than the editor allows, for the test
        idle.text = " \\b";
        bool macro = false;
        t->setAntiIdle(idle, [&] { return macro; });
        const qint64 begun = peer.now();
        QTRY_COMPARE_WITH_TIMEOUT(peer.received(), QByteArray(" \b"), 4000);
        QVERIFY2(peer.lastAt() - begun >= 990 && peer.lastAt() - begun <= 2000, qPrintable(QString::number(peer.lastAt() - begun)));
        // Typing starts the time again.
        (void)peer.take();
        for (int i = 0; i < 6; ++i) {
            QTest::qWait(300);
            c().routeKeyboardInput(p, "k");
        }
        QTRY_COMPARE(peer.received(), QByteArray("kkkkkk"));
        // Not at a password prompt, not beside a macro, not during a file transfer.
        (void)peer.take();
        peer.say("\r\nPassword: ");
        QTRY_VERIFY(t->view()->visibleText().contains(QStringLiteral("Password:")));
        QTest::qWait(2300);
        QVERIFY2(peer.received().isEmpty(), peer.received().constData());
        c().routeKeyboardInput(p, "\r");
        peer.say("\r\n$ ");
        macro = true;
        QTRY_COMPARE(peer.received(), QByteArray("\r"));
        (void)peer.take();
        QTest::qWait(1500);
        QVERIFY(peer.received().isEmpty());
        macro = false;
        QTRY_COMPARE_WITH_TIMEOUT(peer.received(), QByteArray(" \b"), 4000);
        (void)peer.take();
        const QString folder = m_dir.filePath(QStringLiteral("in"));
        QVERIFY(QDir().mkpath(folder));
        QVERIFY(t->transfer()->startReceive(st::xfer::Kind::Zmodem, folder));
        QTest::qWait(2300);
        QVERIFY(!peer.received().contains(" \b"));
        t->transfer()->cancel();
        // It goes on while locked, like keepalive.
        QTRY_VERIFY(!t->transfer()->active());
        c().locks().lockPanes({p}, SecureString("x"), true, {});
        QTRY_VERIFY(c().isLocked(p));
        (void)peer.take();
        QTRY_VERIFY_WITH_TIMEOUT(peer.received().contains(" \b"), 4000);
    }

    void antiIdleIsASetting() {
        SavedSession s;
        s.name = "tmout";
        s.protocol = Protocol::RawTcp;
        s.raw.host = "h";
        s.raw.port = 23;
        s = m_manager->createSession(s).value();
        QVERIFY(s.antiIdle == AntiIdle{} && !s.antiIdle.enabled);
        s.antiIdle = {true, 600, "\\r"};
        QVERIFY(m_manager->updateSession(s).ok());
        QVERIFY(m_manager->getSession(s.id).value().antiIdle == s.antiIdle);
        for (const AntiIdle& bad : {AntiIdle{true, 9, "x"}, AntiIdle{true, 86401, "x"}, AntiIdle{true, 60, "\\q"}, AntiIdle{true, 60, ""}, AntiIdle{true, 60, std::string(256, 'x')}}) {
            auto wrong = s;
            wrong.antiIdle = bad;
            QVERIFY(!m_manager->updateSession(wrong).ok());
        }
        // Several sessions at once.
        BulkChange change;
        change.fields = {BulkField::AntiIdle};
        change.values.antiIdle = {true, 300, " \\b"};
        QVERIFY(applyBulk(s, change).antiIdle == change.values.antiIdle);
        QCOMPARE(QString::fromStdString(bulkValueText(s, BulkField::AntiIdle, {})), QStringLiteral("\"\\r\" after 600 s"));
        // An import has it switched off, and says so.
        const auto parsed = parseExport(exportSessions(*m_manager));
        QVERIFY2(parsed.bundle.has_value(), parsed.error.c_str());
        bool found = false;
        for (const auto& e : parsed.bundle->sessions) {
            if (e.session.name != "tmout") continue;
            found = true;
            QVERIFY(!e.session.antiIdle.enabled);
            QCOMPARE(e.session.antiIdle.seconds, 600);
            QCOMPARE(e.session.antiIdle.text, std::string("\\r"));
        }
        QVERIFY(found);
        QVERIFY(std::any_of(parsed.bundle->notes.begin(), parsed.bundle->notes.end(), [](const std::string& n) { return n.find("against being logged out was switched off") != std::string::npos; }));
        // The editor says what is wrong.
        AntiIdleEditor editor;
        editor.setValue({true, 60, "\\q"});
        QVERIFY(editor.problem()->text().contains(QStringLiteral("unknown escape")));
        editor.text()->setText(QStringLiteral("\\r"));
        QVERIFY(!editor.problem()->text().contains(QStringLiteral("escape")));
        QVERIFY((editor.value() == AntiIdle{true, 60, "\\r"}));
    }

    // The setting reaches the pane, also after a reconnect.
    void theSessionsSettingIsUsed() {
        Peer peer;
        const PaneId p = open(peer.port(), [](SavedSession& s) { s.antiIdle = {true, 10, "idle\\r"}; });
        QVERIFY(p != kNoId);
        QTRY_COMPARE_WITH_TIMEOUT(peer.received(), QByteArray("idle\r"), 13000);
    }
};

QTEST_MAIN(TextFilesTest)
#include "test_text_files.moc"
