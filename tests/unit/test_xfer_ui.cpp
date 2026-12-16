// Phase 10 part 5: X/Y/ZMODEM in the application. A pane runs a real raw TCP connection to a loopback peer; the peer
// runs a protocol engine in the role that sz/rz play on a real host. Covered: auto-detection only offers (nothing starts
// before the user agreed), received bytes bypass the terminal, keyboard input is not sent and broadcast skips the pane
// during a transfer, every received file is confirmed with its name and destination, an existing file is never replaced
// unasked, a remote "rz" only ever gets the files the user picked, decline and cancel send 5 x CAN, the panel shows the
// transfer, line mapping is off while a transfer runs, and user-started X/Y/ZMODEM in both directions.
#include <QApplication>
#include <QDockWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QTimer>
#include <QTemporaryDir>
#include <QCryptographicHash>
#include <QtTest>

#include <filesystem>
#include <fstream>
#include <iterator>

#include "conn_fixture.h"
#include <windows.h>
#include "sftp/SftpTransferModel.h"
#include "terminal/LoopbackTransport.h"
#include "terminal/TerminalSession.h"
#include "ui/ActiveTerminal.h"
#include "ui/MainWindow.h"
#include "ui/WindowManager.h"
#include "ui/TerminalTransfer.h"
#include "shell/ShellDiscovery.h"
#include "ui/WorkspaceController.h"
#include "app/Settings.h"
#include "xfer/Crc.h"
#include "xfer/Engine.h"
#include "xfer/Zmodem.h"

using namespace st::ui;
using namespace st::workspace;
using namespace conntest;
using namespace std::chrono_literals;
using st::xfer::Clock;
using st::xfer::Disposition;
using st::xfer::Engine;
using st::xfer::Kind;

namespace {

namespace fs = std::filesystem;

QString screenText(ActiveTerminal* t) {
    QString all;
    const auto& term = t->session()->terminal();
    for (int r = 0; r < term.rows(); ++r) {
        std::string row;
        for (const auto& c : term.screen().row(r).cells) {
            if (!c.isContinuation()) st::term::appendCellText(row, c, term.clusters());
        }
        all += QString::fromStdString(row).trimmed() + QLatin1Char('\n');
    }
    return all;
}

std::string randomBytes(std::size_t n, quint32 seed) {
    QRandomGenerator rng(seed);
    std::string s(n, '\0');
    for (auto& c : s) c = static_cast<char>(rng.bounded(256));
    return s;
}

std::string readFile(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

/// The remote program's files (in memory): what a remote sz sends or a remote rz received.
struct RemoteFiles final : st::xfer::ReceiverSink, st::xfer::SenderSource {
    std::vector<std::pair<std::string, std::string>> toSend;
    std::size_t next = 0, pos = 0;
    std::map<std::string, std::string> received;
    std::string current;
    std::mutex mutex;  // the test thread reads `received` while the peer thread writes it

    std::optional<st::xfer::FileInfo> nextFile() override {
        if (next >= toSend.size()) return std::nullopt;
        current = toSend[next].first;
        pos = 0;
        st::xfer::FileInfo info;
        info.name = toSend[next].first;
        info.size = toSend[next].second.size();
        ++next;
        return info;
    }
    std::size_t read(char* buffer, std::size_t capacity, bool& error) override {
        error = false;
        const std::string& d = toSend[next - 1].second;
        const std::size_t n = std::min(capacity, d.size() - pos);
        std::memcpy(buffer, d.data() + pos, n);
        pos += n;
        return n;
    }
    bool seek(std::uint64_t offset) override {
        pos = static_cast<std::size_t>(offset);
        return offset <= toSend[next - 1].second.size();
    }
    std::uint32_t crc32(std::uint64_t length) override { return st::xfer::crc32(std::string_view(toSend[next - 1].second).substr(0, length)); }
    std::optional<st::xfer::Decision> offer(const st::xfer::FileInfo& info) override {
        std::lock_guard lock(mutex);
        current = info.name.empty() ? std::string("xmodem") : info.name;
        received[current].clear();
        return st::xfer::Decision{};
    }
    bool write(std::string_view data) override {
        std::lock_guard lock(mutex);
        received[current].append(data);
        return true;
    }
    void fileDone(bool) override {}
    std::map<std::string, std::string> snapshot() {
        std::lock_guard lock(mutex);
        return received;
    }
};

/// Runs `engine` on the peer's socket like a remote sz/rz: prints `preface` first, then speaks the protocol until it
/// ends (or the time runs out). `received` collects every byte the pane sent (for cancel checks).
struct RemoteRun {
    std::atomic<bool> finished{false};
    std::atomic<int> state{-1};
    std::string error;
    std::mutex mutex;
    QByteArray fromPane;
    QByteArray sent() {
        std::lock_guard lock(mutex);
        return fromPane;
    }
};

void runRemote(Engine& engine, net::SocketHandle s, TcpPeer& peer, const QByteArray& preface, RemoteRun& run, std::chrono::milliseconds startDelay = 0ms) {
    if (!preface.isEmpty()) peer.sendAll(s, preface);
    std::this_thread::sleep_for(startDelay);
    engine.start(Clock::now());
    const auto deadline = Clock::now() + 120s;
    std::vector<char> buffer(64 * 1024);
    while (!peer.stopping() && Clock::now() < deadline) {
        st::xfer::produce(engine, 256 * 1024, Clock::now());
        const std::string out = engine.takeOutput();
        if (!out.empty() && !peer.sendAll(s, QByteArray(out.data(), static_cast<qsizetype>(out.size())))) break;
        if (engine.finished()) break;
        net::IoStatus io = net::IoStatus::Ok;
        const long n = net::recvSome(s, buffer.data(), buffer.size(), io);
        if (io == net::IoStatus::Closed || io == net::IoStatus::Error) break;
        if (n > 0) {
            {
                std::lock_guard lock(run.mutex);
                run.fromPane.append(buffer.data(), n);
            }
            engine.receive(std::string_view(buffer.data(), static_cast<std::size_t>(n)), Clock::now());
        } else {
            std::this_thread::sleep_for(1ms);
        }
        engine.tick(Clock::now());
    }
    run.error = engine.error();
    run.state = static_cast<int>(engine.state());
    // Like a shell after sz/rz: its prompt right behind the last protocol bytes, then echo what the user types.
    if (engine.state() == Engine::State::Done) peer.sendAll(s, "REMOTE-PROMPT$ ");
    run.finished = true;
    char b[4096];
    while (!peer.stopping()) {
        net::IoStatus io = net::IoStatus::Ok;
        const long n = net::recvSome(s, b, sizeof b, io);
        if (io == net::IoStatus::Closed || io == net::IoStatus::Error) return;
        if (n > 0) {
            {
                std::lock_guard lock(run.mutex);
                run.fromPane.append(b, n);
            }
            peer.sendAll(s, QByteArray(b, n));
        } else {
            std::this_thread::sleep_for(2ms);
        }
    }
}

/// Recorded answers of the fake dialogs.
struct Asked {
    QList<bool> detected;            // confirmDetected(remoteSends)
    QStringList files;               // confirmFile names
    QStringList folders;             // confirmFile destinations
    QList<bool> exists;
    int folderPicks = 0;
    int filePicks = 0;
};

}  // namespace

class XferUiTest : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    int m_counter = 0;

    fs::path freshFolder() {
        const fs::path p = fs::path(m_dir.path().toStdWString()) / ("f" + std::to_string(++m_counter));
        fs::create_directories(p);
        return p;
    }

    /// A raw TCP pane to the peer, with fake dialogs that answer from the given policy.
    struct Fixture {
        WorkspaceController c;
        PaneId pane{};
        ActiveTerminal* term = nullptr;
        Asked asked;
        bool acceptDetected = true;
        QString folder;
        QStringList pick;
        QString saveFile;
        Disposition answer = Disposition::Write;
        bool answerForAll = false;
    };

    bool open(Fixture& f, std::uint16_t port, bool lfAsCrLf = false) {
        TerminalTransferDialogs d;
        d.confirmDetected = [&f](bool remoteSends) {
            f.asked.detected << remoteSends;
            return f.acceptDetected;
        };
        d.pickFolder = [&f] {
            ++f.asked.folderPicks;
            return f.folder;
        };
        d.pickFiles = [&f](bool) {
            ++f.asked.filePicks;
            return f.pick;
        };
        d.pickSaveFile = [&f] { return f.saveFile; };
        d.confirmFile = [&f](const QString& name, qint64, bool exists, const QString& folder) {
            f.asked.files << name;
            f.asked.folders << folder;
            f.asked.exists << exists;
            return TerminalTransferDialogs::FileAnswer{f.answer, f.answerForAll};
        };
        f.c.setTransferDialogs(d);
        st::conn::RawTcpConfig raw;
        raw.endpoint.host = "127.0.0.1";
        raw.endpoint.port = port;
        raw.line.receiveLfAsCrLf = lfAsCrLf;
        const auto pane = f.c.openRawTcp(raw);
        if (!pane) return false;
        f.pane = *pane;
        f.term = f.c.terminal(*pane);
        return QTest::qWaitFor([&f] { return f.term->status() == PaneStatus::Running; }, 10000);
    }

    static void close(Fixture& f) {
        f.c.shutdown();
        f.c.destroyAllTerminals();
    }

private slots:
    // Phase 12 soak finding: the remembered output tail kept the allocation of every temporary it was cut from, so its
    // buffer grew with all output a pane ever received (about 10 KB a minute per busy pane). It must stay small.
    void recentTailStaysSmallWhateverPasses() {
        st::term::TerminalConfig config;
        st::terminal::TerminalSession session(config);
        st::terminal::LoopbackTransport loop;
        session.attachTransport(&loop);
        loop.open();
        st::ui::TerminalTransfer transfer(&session);
        const QByteArray line = QByteArray(200, 'x') + "\r";
        for (int i = 0; i < 20000; ++i) {
            loop.write(line);  // echoed back as received output: about 4 MB through the receive filter
            if (i % 2000 == 0) QCoreApplication::processEvents();
        }
        loop.write("ab");  // short chunks are combined with what was kept
        loop.write("c");
        QCoreApplication::processEvents();
        qInfo("tail capacity after ~4 MB: %lld bytes", static_cast<long long>(transfer.recentTailCapacity()));
        QVERIFY(transfer.recentTailCapacity() <= 64);
    }

    // A remote sz: the header is detected, the user is asked first, then for the folder, then for each file with its
    // name and destination. The transfer's bytes never reach the screen; the text before them does.
    void remoteSendIsOfferedConfirmedAndReceived() {
        RemoteFiles remote;
        remote.toSend = {{"report.pdf", randomBytes(700 * 1024 + 3, 1)}, {"notes.txt", "line one\nline two\n"}};
        auto engine = st::xfer::makeZmodemSender(remote);
        RemoteRun run;
        TcpPeer peer([&](net::SocketHandle s, TcpPeer& p) { runRemote(*engine, s, p, "$ sz report.pdf notes.txt\r\n", run); });
        Fixture f;
        f.folder = QString::fromStdWString(freshFolder().wstring());
        QVERIFY(open(f, peer.port(), /*lfAsCrLf*/ true));  // line mapping must not touch the transfer
        QTRY_VERIFY_WITH_TIMEOUT(run.finished.load(), 60000);
        QCOMPARE(run.state.load(), static_cast<int>(Engine::State::Done));
        QCOMPARE(f.asked.detected, QList<bool>{true});
        QCOMPARE(f.asked.folderPicks, 1);
        QCOMPARE(f.asked.files, QStringList({"report.pdf", "notes.txt"}));
        QCOMPARE(f.asked.folders.value(0), QDir::toNativeSeparators(f.folder));
        QVERIFY(readFile(fs::path(f.folder.toStdWString()) / "report.pdf") == remote.toSend[0].second);
        QCOMPARE(QString::fromStdString(readFile(fs::path(f.folder.toStdWString()) / "notes.txt")), QString("line one\nline two\n"));
        QTRY_VERIFY_WITH_TIMEOUT(!f.term->transfer()->active(), 5000);
        const QString screen = screenText(f.term);
        QVERIFY(screen.contains("$ sz report.pdf notes.txt"));
        QTRY_VERIFY_WITH_TIMEOUT(screenText(f.term).contains("REMOTE-PROMPT$"), 5000);  // output after the end is shown
        QVERIFY2(!screen.contains("B00") && !screen.contains("B01"), qPrintable(screen));  // no protocol bytes shown
        QTRY_VERIFY_WITH_TIMEOUT(screenText(f.term).contains("2 files received"), 5000);  // the summary (parsed asynchronously)
        QCOMPARE(f.term->transfer()->progress().state, st::sftp::TransferState::Completed);
        close(f);
    }

    // Declining: nothing is written, the remote program is told to stop (5 x CAN), and the pane is usable again.
    void declinedOfferCancelsTheRemoteAndWritesNothing() {
        RemoteFiles remote;
        remote.toSend = {{"secret.bin", randomBytes(4096, 2)}};
        auto engine = st::xfer::makeZmodemSender(remote);
        RemoteRun run;
        TcpPeer peer([&](net::SocketHandle s, TcpPeer& p) { runRemote(*engine, s, p, "sz secret.bin\r\n", run); });
        Fixture f;
        f.acceptDetected = false;
        const fs::path folder = freshFolder();
        f.folder = QString::fromStdWString(folder.wstring());
        QVERIFY(open(f, peer.port()));
        QTRY_VERIFY_WITH_TIMEOUT(run.finished.load(), 30000);
        QCOMPARE(run.state.load(), static_cast<int>(Engine::State::Cancelled));
        QCOMPARE(f.asked.folderPicks, 0);
        QVERIFY(fs::is_empty(folder));
        QVERIFY(!f.term->transfer()->active());
        QVERIFY(!f.term->session()->inputBlocked());
        QTRY_VERIFY_WITH_TIMEOUT(screenText(f.term).contains("declined"), 5000);
        f.c.routeKeyboardInput(f.pane, "ls\r");  // input works again (the peer echoes)
        QTRY_VERIFY_WITH_TIMEOUT(screenText(f.term).contains("ls"), 5000);
        close(f);
    }

    // An existing file is never replaced unless the user says so; "Skip" keeps it, the transfer continues.
    void existingFileIsNotReplacedUnasked() {
        RemoteFiles remote;
        remote.toSend = {{"config.ini", "new content"}, {"extra.txt", "extra"}};
        auto engine = st::xfer::makeZmodemSender(remote);
        RemoteRun run;
        TcpPeer peer([&](net::SocketHandle s, TcpPeer& p) { runRemote(*engine, s, p, {}, run); });
        Fixture f;
        const fs::path folder = freshFolder();
        std::ofstream(folder / "config.ini", std::ios::binary) << "mine";
        f.folder = QString::fromStdWString(folder.wstring());
        f.answer = Disposition::Skip;
        QVERIFY(open(f, peer.port()));
        QTRY_VERIFY_WITH_TIMEOUT(run.finished.load(), 30000);
        QCOMPARE(f.asked.exists.value(0), true);
        QCOMPARE(QString::fromStdString(readFile(folder / "config.ini")), QString("mine"));
        QVERIFY(!fs::exists(folder / "extra.txt"));  // skipped too (the same answer)
        QTRY_VERIFY_WITH_TIMEOUT(!f.term->transfer()->active(), 5000);
        QCOMPARE(f.term->transfer()->progress().filesSkipped, std::uint32_t(2));
        close(f);
    }

    // Unsafe remote names (paths, devices, streams) are refused without asking and never written anywhere.
    void hostileRemoteNamesAreRefused() {
        RemoteFiles remote;
        remote.toSend = {{"../../escape.txt", "a"}, {"CON", "b"}, {"x.txt:stream", "c"}, {"ok.txt", "d"}};
        auto engine = st::xfer::makeZmodemSender(remote);
        RemoteRun run;
        TcpPeer peer([&](net::SocketHandle s, TcpPeer& p) { runRemote(*engine, s, p, {}, run); });
        Fixture f;
        // Two levels below a fresh folder, so that "../../escape.txt" would land inside this test's own temporary
        // directory (never in a shared one, where an earlier run could have left a file).
        const fs::path folder = freshFolder() / "in" / "here";
        fs::create_directories(folder);
        f.folder = QString::fromStdWString(folder.wstring());
        QVERIFY(open(f, peer.port()));
        QTRY_VERIFY_WITH_TIMEOUT(run.finished.load(), 30000);
        QCOMPARE(f.asked.files, QStringList({"escape.txt", "ok.txt"}));  // only the last component, after sanitising
        QVERIFY(!fs::exists(folder.parent_path() / "escape.txt"));
        QVERIFY(!fs::exists(folder.parent_path().parent_path() / "escape.txt"));
        QCOMPARE(QString::fromStdString(readFile(folder / "ok.txt")), QString("d"));
        std::size_t count = 0;
        for ([[maybe_unused]] const auto& e : fs::directory_iterator(folder)) ++count;
        QCOMPARE(count, std::size_t(2));  // escape.txt and ok.txt, nothing else
        close(f);
    }

    // A remote rz: the user is asked, picks files, and the remote side receives exactly those, nothing else.
    void remoteReceiveGetsOnlyThePickedFiles() {
        RemoteFiles remote;
        auto engine = st::xfer::makeZmodemReceiver(remote);
        RemoteRun run;
        TcpPeer peer([&](net::SocketHandle s, TcpPeer& p) { runRemote(*engine, s, p, "$ rz\r\n", run); });
        Fixture f;
        const fs::path folder = freshFolder();
        std::ofstream(folder / "picked.bin", std::ios::binary) << randomBytes(300 * 1024, 3);
        std::ofstream(folder / "not-picked.txt", std::ios::binary) << "private";
        f.pick = {QString::fromStdWString((folder / "picked.bin").wstring())};
        QVERIFY(open(f, peer.port()));
        QTRY_VERIFY_WITH_TIMEOUT(run.finished.load(), 60000);
        QCOMPARE(run.state.load(), static_cast<int>(Engine::State::Done));
        QCOMPARE(f.asked.detected, QList<bool>{false});
        QCOMPARE(f.asked.filePicks, 1);
        const auto got = remote.snapshot();
        QCOMPARE(got.size(), std::size_t(1));
        QVERIFY(got.count("picked.bin") == 1);
        QVERIFY(got.at("picked.bin") == readFile(folder / "picked.bin"));
        QVERIFY(!run.sent().contains("private"));
        QVERIFY(!run.sent().contains(QByteArray::fromStdString((folder / "picked.bin").string())));  // no local path
        close(f);
    }

    // During a transfer: typed input is not sent, broadcast skips the pane; afterwards both work again.
    void inputAndBroadcastSkipTheTransferPane() {
        RemoteFiles remote;
        remote.toSend = {{"slow.bin", randomBytes(2 * 1024 * 1024, 4)}};
        auto engine = st::xfer::makeZmodemSender(remote);
        RemoteRun run;
        TcpPeer peer([&](net::SocketHandle s, TcpPeer& p) { runRemote(*engine, s, p, {}, run); });
        MultiPeer other([](int, auto s, MultiPeer& p) { p.echo(s); });
        Fixture f;
        f.folder = QString::fromStdWString(freshFolder().wstring());
        bool released = false;
        f.answer = Disposition::Write;
        // Hold the file question open until the test typed: the transfer owns the pane meanwhile.
        TerminalTransferDialogs d;
        d.confirmDetected = [](bool) { return true; };
        d.pickFolder = [&f] { return f.folder; };
        d.confirmFile = [&](const QString&, qint64, bool, const QString&) {
            (void)QTest::qWaitFor([&] { return released; }, 10000);  // an event loop runs meanwhile, like a modal dialog's
            return TerminalTransferDialogs::FileAnswer{Disposition::Write, false};
        };
        st::conn::RawTcpConfig raw;
        raw.endpoint.host = "127.0.0.1";
        raw.endpoint.port = peer.port();
        f.c.setTransferDialogs(d);
        const auto pane = f.c.openRawTcp(raw);
        QVERIFY(pane);
        f.pane = *pane;
        f.term = f.c.terminal(*pane);
        raw.endpoint.port = other.port();
        const auto otherPane = f.c.openRawTcp(raw, Placement::NewPane);
        QVERIFY(otherPane);
        QTRY_VERIFY_WITH_TIMEOUT(f.term->transfer()->active(), 15000);
        QTRY_VERIFY_WITH_TIMEOUT(f.c.terminal(*otherPane)->status() == PaneStatus::Running, 10000);
        f.c.setBroadcastMode(BroadcastMode::EntireWorkspace);
        f.c.routeKeyboardInput(f.pane, "typed-during-transfer\r");
        QTest::qWait(300);
        QVERIFY(!run.sent().contains("typed-during-transfer"));                                    // not sent here
        QTRY_VERIFY_WITH_TIMEOUT(screenText(f.c.terminal(*otherPane)).contains("typed-during-transfer"), 5000);  // others got it
        released = true;
        QTRY_VERIFY_WITH_TIMEOUT(run.finished.load(), 60000);
        QTRY_VERIFY_WITH_TIMEOUT(!f.term->transfer()->active(), 5000);
        f.c.setBroadcastMode(BroadcastMode::Disabled);
        f.c.routeKeyboardInput(f.pane, "after\r");
        QTRY_VERIFY_WITH_TIMEOUT(run.sent().contains("after"), 5000);
        close(f);
    }

    // Cancel from this side during a transfer: 5 x CAN reach the remote program, the partial is kept for a resume.
    void cancelDuringATransferStopsBothSides() {
        RemoteFiles remote;
        remote.toSend = {{"big.bin", randomBytes(64 * 1024 * 1024, 5)}};
        auto engine = st::xfer::makeZmodemSender(remote);
        RemoteRun run;
        TcpPeer peer([&](net::SocketHandle s, TcpPeer& p) { runRemote(*engine, s, p, {}, run); });
        Fixture f;
        const fs::path folder = freshFolder();
        f.folder = QString::fromStdWString(folder.wstring());
        QVERIFY(open(f, peer.port()));
        QTRY_VERIFY_WITH_TIMEOUT(f.term->transfer()->progress().bytesDone > 512 * 1024, 30000);
        f.term->transfer()->cancel();
        QTRY_VERIFY_WITH_TIMEOUT(run.finished.load(), 15000);
        QCOMPARE(run.state.load(), static_cast<int>(Engine::State::Cancelled));
        QVERIFY(run.sent().contains(QByteArray(5, '\x18')));
        QTRY_VERIFY_WITH_TIMEOUT(!f.term->transfer()->active(), 5000);
        QCOMPARE(f.term->transfer()->progress().state, st::sftp::TransferState::Cancelled);
        QVERIFY(!fs::exists(folder / "big.bin"));
        QVERIFY(fs::exists(folder / ".big.bin.stpart"));
        QTRY_VERIFY_WITH_TIMEOUT(screenText(f.term).contains("cancelled"), 5000);
        close(f);
    }

    // Started from the menu: XMODEM and YMODEM in both directions (the remote side waits, as rx/sx/rb/sb do).
    void userStartedXAndYmodemBothWays() {
        for (const Kind kind : {Kind::Xmodem, Kind::Ymodem}) {
            for (const bool upload : {false, true}) {
                RemoteFiles remote;
                const std::string data = randomBytes(150 * 1024 + 77, 6);
                remote.toSend = {{"fw.bin", data}};
                std::unique_ptr<Engine> engine;
                if (kind == Kind::Xmodem) engine = upload ? st::xfer::makeXmodemReceiver(remote, {true, false, {}}) : st::xfer::makeXmodemSender(remote, {true, true, {}});
                else engine = upload ? st::xfer::makeYmodemReceiver(remote) : st::xfer::makeYmodemSender(remote);
                RemoteRun run;
                // The remote program starts after the user chose the menu entry (a second later).
                TcpPeer peer([&](net::SocketHandle s, TcpPeer& p) { runRemote(*engine, s, p, {}, run, upload ? 0ms : 1000ms); });
                Fixture f;
                const fs::path folder = freshFolder();
                f.folder = QString::fromStdWString(folder.wstring());
                f.saveFile = QString::fromStdWString((folder / "fw.bin").wstring());
                std::ofstream(folder / "upload.bin", std::ios::binary) << data;
                f.pick = {QString::fromStdWString((folder / "upload.bin").wstring())};
                f.c.setTransferAutoDetect(false);
                QVERIFY(open(f, peer.port()));
                QVERIFY(f.term->transfer()->available());
                if (upload) f.term->transfer()->send(kind);
                else f.term->transfer()->receive(kind);
                QVERIFY(f.term->transfer()->active());
                QTRY_VERIFY_WITH_TIMEOUT(run.finished.load(), 60000);
                QVERIFY2(run.state.load() == static_cast<int>(Engine::State::Done), run.error.c_str());
                QTRY_VERIFY_WITH_TIMEOUT(!f.term->transfer()->active(), 10000);
                QCOMPARE(f.term->transfer()->progress().state, st::sftp::TransferState::Completed);
                if (upload) {
                    const auto got = remote.snapshot();
                    const std::string name = kind == Kind::Xmodem ? "xmodem" : "upload.bin";
                    QVERIFY(got.count(name) == 1);
                    QVERIFY(got.at(name).substr(0, data.size()) == data);  // XMODEM pads the last block
                } else {
                    const std::string got = readFile(folder / "fw.bin");
                    QVERIFY(got.substr(0, data.size()) == data);
                    if (kind == Kind::Ymodem) QCOMPARE(got.size(), data.size());  // exact size from the header
                }
                close(f);
            }
        }
    }

    // Phase 16: another program holds the received file for a moment (a virus scanner does). It was moved into place with one
    // attempt, and when that failed, the transfer still said that the file had been received.
    void aReceivedFileThatIsBrieflyInUseIsPutInPlace_data() {
        QTest::addColumn<int>("kind");
        QTest::addColumn<int>("holdMs");
        QTest::newRow("XMODEM") << static_cast<int>(Kind::Xmodem) << 700;
        QTest::newRow("YMODEM") << static_cast<int>(Kind::Ymodem) << 700;
        QTest::newRow("ZMODEM") << static_cast<int>(Kind::Zmodem) << 700;
        QTest::newRow("ZMODEM, held for good") << static_cast<int>(Kind::Zmodem) << 6000;
    }
    void aReceivedFileThatIsBrieflyInUseIsPutInPlace() {
        QFETCH(int, kind);
        QFETCH(int, holdMs);
        const auto which = static_cast<Kind>(kind);
        RemoteFiles remote;
        const std::string data = randomBytes(64 * 1024, 16);
        remote.toSend = {{"fw.bin", data}};
        const std::unique_ptr<Engine> engine = which == Kind::Xmodem   ? st::xfer::makeXmodemSender(remote, {true, true, {}})
                                               : which == Kind::Ymodem ? st::xfer::makeYmodemSender(remote)
                                                                       : st::xfer::makeZmodemSender(remote, {});
        RemoteRun run;
        TcpPeer peer([&](net::SocketHandle s, TcpPeer& p) { runRemote(*engine, s, p, {}, run, 300ms); });
        Fixture f;
        const fs::path folder = freshFolder();
        f.folder = QString::fromStdWString(folder.wstring());
        f.saveFile = QString::fromStdWString((folder / "fw.bin").wstring());
        f.c.setTransferAutoDetect(false);
        QVERIFY(open(f, peer.port()));
        // Opens the partial file as soon as it is there and does not allow moving it.
        std::atomic<bool> held{false}, stop{false};
        std::thread scanner([&] {
            HANDLE h = INVALID_HANDLE_VALUE;
            while (!stop && h == INVALID_HANDLE_VALUE) {
                h = CreateFileW((folder / ".fw.bin.stpart").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
                if (h == INVALID_HANDLE_VALUE) std::this_thread::sleep_for(1ms);
            }
            held = h != INVALID_HANDLE_VALUE;
            std::error_code ec;  // from the moment all the data is in it
            while (!stop && fs::file_size(folder / ".fw.bin.stpart", ec) < data.size()) std::this_thread::sleep_for(1ms);
            for (int ms = 0; ms < holdMs && !stop; ms += 10) std::this_thread::sleep_for(10ms);
            if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        });
        QString summary;
        bool ok = false;
        int ended = 0;
        connect(f.term->transfer(), &TerminalTransfer::finished, this, [&](bool good, const QString& text) {
            ok = good;
            summary = text;
            ++ended;
        });
        f.term->transfer()->receive(which);
        const bool over = QTest::qWaitFor([&] { return ended > 0; }, 30000);
        const bool wasHeld = held;
        const bool there = fs::exists(folder / "fw.bin");
        stop = true;
        scanner.join();
        QVERIFY(over && wasHeld);
        if (holdMs < 2000) {
            QVERIFY2(there, qPrintable(summary));
            QVERIFY(readFile(folder / "fw.bin").substr(0, data.size()) == data);
            QVERIFY(ok && !summary.contains(QStringLiteral(".stpart")));
        } else {
            QVERIFY(!there);
            QVERIFY2(!ok && summary.contains(QStringLiteral(".fw.bin.stpart")), qPrintable(summary));  // says where the data is
            QCOMPARE(f.term->transfer()->progress().state, st::sftp::TransferState::Failed);
        }
        close(f);
    }

    // The main window: menu entries follow availability, and the Terminal Transfers panel shows the transfer.
    void mainWindowMenusAndPanel() {
        RemoteFiles remote;
        remote.toSend = {{"panel.bin", randomBytes(256 * 1024, 7)}};
        auto engine = st::xfer::makeZmodemSender(remote);
        RemoteRun run;
        TcpPeer peer([&](net::SocketHandle s, TcpPeer& p) { runRemote(*engine, s, p, {}, run, 1500ms); });
        st::app::Settings settings(m_dir.filePath("settings.ini"));
        MainWindow w(settings);
        const QString folder = QString::fromStdWString(freshFolder().wstring());
        TerminalTransferDialogs d;
        d.confirmDetected = [](bool) { return true; };
        d.pickFolder = [folder] { return folder; };
        d.confirmFile = [](const QString&, qint64, bool, const QString&) { return TerminalTransferDialogs::FileAnswer{Disposition::Write, false}; };
        w.controller().setTransferDialogs(d);
        w.updateActions();
        QVERIFY(!w.action(ActionId::TransferReceiveZmodem)->isEnabled());  // no connection yet
        st::conn::RawTcpConfig raw;
        raw.endpoint.host = "127.0.0.1";
        raw.endpoint.port = peer.port();
        const auto pane = w.controller().openRawTcp(raw);
        QVERIFY(pane);
        QTRY_VERIFY_WITH_TIMEOUT(w.controller().terminal(*pane)->status() == PaneStatus::Running, 10000);
        w.updateActions();
        QVERIFY(w.action(ActionId::TransferReceiveZmodem)->isEnabled());
        QVERIFY(w.action(ActionId::TransferSendXmodem)->isEnabled());
        QVERIFY(!w.action(ActionId::TransferCancel)->isEnabled());
        QVERIFY(w.paletteActions().contains(w.action(ActionId::TransferSendZmodem)));
        QTRY_VERIFY_WITH_TIMEOUT(w.terminalTransferModel()->rowCount() == 1, 15000);
        QVERIFY(w.terminalTransfersDock()->isVisibleTo(&w));
        QTRY_VERIFY_WITH_TIMEOUT(run.finished.load(), 30000);
        QTRY_VERIFY_WITH_TIMEOUT(w.terminalTransferModel()->activeCount() == 0, 10000);
        const auto* p = w.terminalTransferModel()->find(w.terminalTransferModel()->idAt(0));
        QVERIFY(p != nullptr);
        QCOMPARE(p->state, st::sftp::TransferState::Completed);
        QCOMPARE(p->bytesDone, std::uint64_t(256 * 1024));
        w.updateActions();
        QVERIFY(w.action(ActionId::TransferReceiveZmodem)->isEnabled());
        w.controller().shutdown();
        w.controller().destroyAllTerminals();
    }

    // Phase 15 (W3): the tab moves between two windows while a ZMODEM transfer runs in it; the file arrives complete and
    // the list of transfers is in the window that has the pane.
    void aTransferSurvivesMovingItsTabBetweenWindows() {
        RemoteFiles remote;
        remote.toSend = {{"moving.bin", randomBytes(24 * 1024 * 1024 + 5, 15)}};
        auto engine = st::xfer::makeZmodemSender(remote);
        RemoteRun run;
        TcpPeer peer([&](net::SocketHandle s, TcpPeer& p) { runRemote(*engine, s, p, "$ sz moving.bin\r\n", run); });
        st::app::Settings settings(m_dir.filePath("move.ini"));
        MainWindow first(settings);
        first.show();
        const fs::path folder = freshFolder();
        TerminalTransferDialogs d;
        d.confirmDetected = [](bool) { return true; };
        d.pickFolder = [&folder] { return QString::fromStdWString(folder.wstring()); };
        d.confirmFile = [](const QString&, qint64, bool, const QString&) { return TerminalTransferDialogs::FileAnswer{Disposition::Write, false}; };
        WorkspaceController& c = first.controller();
        c.setTransferDialogs(d);
        (void)c.openLoopback();
        st::conn::RawTcpConfig raw;
        raw.endpoint.host = "127.0.0.1";
        raw.endpoint.port = peer.port();
        const PaneId pane = *c.openRawTcp(raw);
        MainWindow* second = first.app().newWindow();
        (void)c.openLoopback();
        ActiveTerminal* term = c.terminal(pane);
        QTRY_VERIFY_WITH_TIMEOUT(term->transfer()->active() && term->transfer()->progress().bytesDone > 100000, 30000);
        int moves = 0;
        while (term->transfer()->active() && moves < 40) {
            const bool inFirst = c.workspace().windowOfPane(pane) == first.windowId();
            QVERIFY(c.moveTabToWindow(c.workspace().pane(pane)->tab, inFirst ? second->windowId() : first.windowId()));
            ++moves;
            if (moves == 1) {
                QVERIFY(term->transfer()->active());
                QVERIFY(second->terminalTransfersDock()->isVisible());
                QCOMPARE(second->terminalTransferModel()->rowCount(), 1);
            }
            QTest::qWait(20);
        }
        qInfo("%d moves while the transfer ran", moves);
        QVERIFY2(moves >= 5, qPrintable(QString::number(moves)));
        QTRY_VERIFY_WITH_TIMEOUT(run.finished.load(), 60000);
        QCOMPARE(run.state.load(), static_cast<int>(Engine::State::Done));
        QTRY_VERIFY_WITH_TIMEOUT(!term->transfer()->active(), 10000);
        const auto sha = [](const std::string& data) { return QCryptographicHash::hash(QByteArrayView(data.data(), static_cast<qsizetype>(data.size())), QCryptographicHash::Sha256); };
        QCOMPARE(sha(readFile(folder / "moving.bin")), sha(remote.toSend[0].second));
        QVERIFY(first.app().quit());
    }

    // The real questions: the file question names the file and the destination; for an existing file the default is
    // Skip (never Overwrite); the detection question's default is Decline.
    void defaultQuestionsShowNameDestinationAndSafeDefaults() {
        const auto d = TerminalTransferDialogs::defaults(nullptr);
        struct Seen {
            QString text;
            QStringList buttons;
            QString defaultButton;
        } seen;
        auto inspectAndClick = [&seen](const QString& click) {
            QTimer::singleShot(50, [&seen, click] {
                auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
                if (box == nullptr) return;
                seen.text = box->text();
                seen.buttons.clear();
                for (QAbstractButton* b : box->buttons()) seen.buttons << b->text();
                seen.defaultButton = box->defaultButton() != nullptr ? box->defaultButton()->text() : QString();
                for (QAbstractButton* b : box->buttons()) {
                    if (b->text() == click) b->click();
                }
            });
        };
        const QString folder = QDir::toNativeSeparators(QStringLiteral("C:/Users/someone/Downloads/in"));
        inspectAndClick("Skip");
        auto a = d.confirmFile(QStringLiteral("report.pdf"), 2048, true, folder);
        QVERIFY2(seen.text.contains("report.pdf") && seen.text.contains(folder), qPrintable(seen.text));
        QVERIFY(seen.buttons.contains("Overwrite") && seen.buttons.contains("Keep both") && seen.buttons.contains("Cancel transfer"));
        QCOMPARE(seen.defaultButton, QString("Skip"));
        QVERIFY(a.disposition == Disposition::Skip);
        inspectAndClick("Receive");
        a = d.confirmFile(QStringLiteral("notes.txt"), -1, false, folder);
        QVERIFY(seen.text.contains("notes.txt") && seen.text.contains(folder));
        QVERIFY(!seen.buttons.contains("Overwrite"));
        QVERIFY(a.disposition == Disposition::Write && !a.forAll);
        inspectAndClick("Decline");
        QVERIFY(!d.confirmDetected(true));
        QCOMPARE(seen.defaultButton, QString("Decline"));
    }

    // A remote rz with nothing picked (the user cancelled the file choice): nothing is read or sent, the remote program
    // gets the cancel sequence and the pane is usable again.
    void remoteReceiveWithNothingPickedSendsNothing() {
        RemoteFiles remote;
        auto engine = st::xfer::makeZmodemReceiver(remote);
        RemoteRun run;
        TcpPeer peer([&](net::SocketHandle s, TcpPeer& p) { runRemote(*engine, s, p, "$ rz\r\n", run); });
        Fixture f;
        f.pick = {};  // the file dialog was cancelled
        QVERIFY(open(f, peer.port()));
        QTRY_VERIFY_WITH_TIMEOUT(run.finished.load(), 30000);
        QCOMPARE(run.state.load(), static_cast<int>(Engine::State::Cancelled));
        QCOMPARE(f.asked.filePicks, 1);
        QVERIFY(remote.snapshot().empty());
        QVERIFY(!run.sent().contains("**\x18" "B00"));  // not even a ZRQINIT: no transfer was started
        QTRY_VERIFY_WITH_TIMEOUT(!f.term->transfer()->active(), 10000);
        close(f);
    }

    // A local shell (ConPTY) cannot carry a transfer: the actions stay off and nothing is detected.
    void localShellOffersNoTransfers() {
        WorkspaceController c;
        c.setShells(st::shell::discoverShells(st::shell::systemDiscoveryEnvironment()));
        const auto pane = c.openLocal(QStringLiteral("cmd"));
        QVERIFY(pane);
        ActiveTerminal* t = c.terminal(*pane);
        QTRY_VERIFY_WITH_TIMEOUT(t->status() == PaneStatus::Running, 15000);
        QVERIFY(!t->transfer()->available());
        c.shutdown();
        c.destroyAllTerminals();
    }
};

QTEST_MAIN(XferUiTest)
#include "test_xfer_ui.moc"
