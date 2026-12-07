// Phase 10 part 5: X/Y/ZMODEM against lrzsz (lsz/lrz/lsx/lrx/lsb/lrb 0.12.20, built into the Linux test container) in
// real panes over SSH and over Telnet (busybox telnetd). sha256 round trips up to 1 GiB, auto-detected sz and rz,
// menu-started XMODEM and YMODEM, an interrupted download resumed with crash recovery, an interrupted upload resumed by
// "rz -r", and hostile ZMODEM streams (ZCOMMAND, path names) replayed by the remote shell. Throughput is printed as
// "XFER-THROUGHPUT ..." lines for the report. Skips (visibly) without Docker.
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QTimer>
#include <QtTest>
#include <filesystem>

#include "security/InMemoryCredentialStore.h"
#include "sessions/SessionManager.h"
#include "ssh_fixture.h"
#include "terminal/TerminalSession.h"
#include "ui/ActiveTerminal.h"
#include "ui/TerminalTransfer.h"
#include "ui/WorkspaceController.h"
#include "ui/WorkspaceView.h"
#include "xfer/Crc.h"

using namespace sshtest;
using st::ui::TerminalTransferDialogs;
using st::workspace::PaneId;
using st::workspace::PaneStatus;
using st::xfer::Disposition;
using st::xfer::Kind;

namespace {

namespace fs = std::filesystem;

QByteArray sha256File(const QString& path, qint64 limit = -1) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash h(QCryptographicHash::Sha256);
    qint64 left = limit < 0 ? f.size() : limit;
    while (left > 0) {
        const QByteArray chunk = f.read(std::min<qint64>(left, 4 << 20));
        if (chunk.isEmpty()) break;
        h.addData(chunk);
        left -= chunk.size();
    }
    return h.result().toHex();
}

// ---- hostile ZMODEM streams, built here (the remote shell replays them with cat)
std::string hexHeader(std::uint8_t type, std::uint32_t pos = 0, std::uint8_t zf0 = 0) {
    std::uint8_t b[5] = {type, static_cast<std::uint8_t>(pos), static_cast<std::uint8_t>(pos >> 8), static_cast<std::uint8_t>(pos >> 16),
                         static_cast<std::uint8_t>(pos >> 24)};
    if (zf0 != 0) b[4] = zf0;
    const std::uint16_t crc = st::xfer::crc16(std::string_view(reinterpret_cast<const char*>(b), 5));
    char hex[32];
    std::snprintf(hex, sizeof hex, "%02x%02x%02x%02x%02x%02x%02x", b[0], b[1], b[2], b[3], b[4], crc >> 8, crc & 0xFF);
    return std::string("**\x18" "B") + hex + "\r\n";
}
std::string subpacket(const std::string& data, char end) {
    std::string out;
    auto put = [&out](std::uint8_t c) {
        if (c == 0x18 || c == 0x10 || c == 0x11 || c == 0x13 || c == 0x90 || c == 0x91 || c == 0x93) {
            out += '\x18';
            out += static_cast<char>(c ^ 0x40);
        } else {
            out += static_cast<char>(c);
        }
    };
    for (char c : data) put(static_cast<std::uint8_t>(c));
    out += '\x18';
    out += end;
    std::string withEnd = data + end;
    const std::uint16_t crc = st::xfer::crc16(withEnd);
    put(static_cast<std::uint8_t>(crc >> 8));
    put(static_cast<std::uint8_t>(crc & 0xFF));
    return out;
}

}  // namespace

class TestXferDocker : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    std::optional<KeyPair> m_key;
    DockerSshd m_srv;
    std::shared_ptr<st::security::InMemoryCredentialStore> m_store;
    std::unique_ptr<st::sessions::SessionManager> m_manager;
    const QString m_password = QStringLiteral("Zm-%1-pw").arg(QRandomGenerator::global()->generate(), 8, 16, QChar('0'));
    int m_marker = 100;

    // What the fake dialogs answer, and what they were asked.
    QString m_folder;
    QStringList m_pick;
    QString m_saveFile;
    bool m_acceptDetected = true;
    QStringList m_askedNames;
    std::function<void()> m_onFirstOffer;

    struct Ws {
        QTemporaryDir data;
        st::ui::WorkspaceController c;
        st::ui::WorkspaceView v{c};
        PaneId pane{};
        explicit Ws(st::sessions::SessionManager* m) {
            c.setSessionManager(m);
            c.setDataDirectory(data.path());
            v.resize(1000, 600);
            v.show();
        }
        ~Ws() {
            c.shutdown();
            c.destroyAllTerminals();
        }
        st::ui::ActiveTerminal* t() const { return c.terminal(pane); }
        const st::term::Terminal& term() const { return t()->session()->terminal(); }
        st::ui::TerminalTransfer* x() const { return t()->transfer(); }
    };

    void installDialogs(Ws& w) {
        TerminalTransferDialogs d;
        d.confirmDetected = [this](bool) { return m_acceptDetected; };
        d.pickFolder = [this] { return m_folder; };
        d.pickFiles = [this](bool) { return m_pick; };
        d.pickSaveFile = [this] { return m_saveFile; };
        d.confirmFile = [this](const QString& name, qint64, bool exists, const QString&) {
            m_askedNames << name;
            if (m_onFirstOffer) {
                auto f = std::move(m_onFirstOffer);
                m_onFirstOffer = nullptr;
                f();
            }
            return TerminalTransferDialogs::FileAnswer{exists ? Disposition::Overwrite : Disposition::Write, false};
        };
        w.c.setTransferDialogs(d);
    }

    std::unique_ptr<Ws> openSsh() {
        auto w = std::make_unique<Ws>(m_manager.get());
        installDialogs(*w);
        st::sessions::SavedSession s;
        s.name = "xfer-ssh-" + std::to_string(++m_marker);
        s.protocol = st::sessions::Protocol::Ssh;
        s.ssh.host = "127.0.0.1";
        s.ssh.port = m_srv.port();
        s.ssh.username = "tester";
        s.ssh.auth = st::sessions::SshAuthMethod::PublicKey;
        s.ssh.privateKeyPath = m_key->privatePath.toStdString();
        s.ssh.hostKeyPolicy = st::sessions::KnownHostPolicy::AcceptNew;
        const auto saved = m_manager->createSession(s);
        if (!saved.ok()) return nullptr;
        const auto pane = w->c.openSaved(QString::fromStdString(saved.value().id));
        if (!pane) return nullptr;
        w->pane = *pane;
        if (!QTest::qWaitFor([&] { return w->t()->status() == PaneStatus::Running; }, 30000)) return nullptr;
        if (!shell(*w, "export PS1='$ '")) return nullptr;
        return w;
    }

    std::unique_ptr<Ws> openTelnet() {
        auto w = std::make_unique<Ws>(m_manager.get());
        installDialogs(*w);
        st::conn::TelnetConfig cfg;
        cfg.endpoint.host = "127.0.0.1";
        cfg.endpoint.port = m_srv.telnetPort();
        const auto pane = w->c.openTelnet(cfg);
        if (!pane) return nullptr;
        w->pane = *pane;
        if (!QTest::qWaitFor([&] { return screenContains(w->term(), "login:"); }, 30000)) return nullptr;
        w->t()->session()->sendText("tester\r");
        if (!QTest::qWaitFor([&] { return screenContains(w->term(), "Password:"); }, 20000)) return nullptr;
        w->t()->session()->sendBytes(m_password.toUtf8() + "\r");
        if (!shell(*w, "export PS1='$ ' TERM=xterm-256color")) return nullptr;
        return w;
    }

    /// Runs `command` in the pane's shell and waits until it finished (a marker line).
    bool shell(Ws& w, const QString& command, int ms = 30000) {
        const int n = ++m_marker;
        w.t()->session()->sendText(command + QStringLiteral("; echo DONE_$((%1+1))\r").arg(n - 1));
        const std::string marker = "DONE_" + std::to_string(n);
        const bool ok = QTest::qWaitFor(
            [&] {
                for (int r = 0; r < w.term().rows(); ++r) {
                    if (rowText(w.term(), r) == marker) return true;
                }
                return false;
            },
            ms);
        if (!ok) qWarning().noquote() << "shell command did not finish:" << command << "\n" << QString::fromStdString(screenText(w.term()));
        return ok;
    }
    static QString why(Ws& w) {
        return QString("transfer state %1, error \"%2\", screen:\n%3")
            .arg(static_cast<int>(w.x()->progress().state))
            .arg(QString::fromStdString(w.x()->progress().error.message), QString::fromStdString(screenText(w.term())));
    }
    /// A menu-started X/YMODEM upload of one.bin (1 MiB) to lrzsz's rb/rx. Every data block must be acknowledged and
    /// the remote file must hold every byte. The end handshake is an expected failure: lrzsz 0.12.20 as built here
    /// (Alpine, musl) never answers EOT in its X/YMODEM receivers; lsx -> lrx through two ptys (socat) hangs the same
    /// way after all data arrived, and lsb -> lrb does not even start. After 15 s the user cancels, the remote program
    /// is stopped and the pane must be usable again.
    void lrzszUpload(Ws& w, Kind kind, const QString& command, const QString& remoteFile, const char* label) {
        m_pick = {QDir(m_folder).filePath("one.bin")};
        QElapsedTimer t;
        t.start();
        w.t()->session()->sendText(command + "\r");
        QTest::qWait(800);
        QStringList trace;  // ST_XFER_TRACE=1: the first exchanges with times
        QMetaObject::Connection tracing;
        if (qEnvironmentVariableIsSet("ST_XFER_TRACE")) {
            tracing = connect(w.x(), &st::ui::TerminalTransfer::traffic, this, [&trace, &t](bool out, const QByteArray& b) {
                if (trace.size() < 60) trace << QString("%1 ms %2 %3 (%4)").arg(t.elapsed()).arg(out ? ">" : "<").arg(QString::fromLatin1(b.left(8).toHex(' '))).arg(b.size());
            });
        }
        const auto dumpTrace = qScopeGuard([&] {
            if (tracing) disconnect(tracing);
            if (!trace.isEmpty()) qInfo().noquote() << "XFER-TRACE" << label << "\n" << trace.join('\n');
        });
        t.restart();
        w.x()->send(kind);
        QVERIFY(w.x()->active());
        // All blocks out and acknowledged (the sender reaches the end of the file only after the last ACK).
        QVERIFY2(waitProgress(w, [&] { return w.x()->progress().bytesDone >= (1u << 20) || !w.x()->active(); }, 300000), qPrintable(why(w)));
        const qint64 dataMs = t.elapsed();
        (void)waitActive(w, false, 15000);  // the EOT handshake
        const bool completed = !w.x()->active() && w.x()->progress().state == st::sftp::TransferState::Completed;
        if (w.x()->active()) {
            qInfo().noquote() << "XFER-KNOWN" << label << ": all data sent and acknowledged, no answer to EOT within 15 s; cancelled";
            w.x()->cancel();
            QTRY_VERIFY_WITH_TIMEOUT(!w.x()->active(), 30000);
        }
        QVERIFY(m_srv.exec("pkill -TERM -x rb; pkill -TERM -x lrb; pkill -TERM -x rx; pkill -TERM -x lrx; sleep 1; true").ok());
        w.t()->session()->sendBytes("\x03");
        QVERIFY(shell(w, "stty sane; echo after-upload"));
        QCOMPARE(remoteSha(remoteFile, 1 << 20), remoteSha("/tmp/x/one.bin"));  // every byte arrived
        reportRate(label, 1 << 20, dataMs);
        QEXPECT_FAIL("", "lrzsz 0.12.20 (Alpine/musl build) X/YMODEM receivers do not answer EOT (also lsx -> lrx)", Continue);
        QVERIFY(completed);
    }
    /// Waits in a real event loop until the pane's transfer is (in)active. QTest::qWaitFor sleeps the GUI thread for
    /// 10 ms between its checks, which delays every step that needs the GUI thread (each protocol round trip of a
    /// transfer) by up to 10 ms; the application's event loop wakes at once, and so does this wait.
    static bool waitActive(Ws& w, bool want, int ms) {
        if (w.x()->active() == want) return true;
        QEventLoop loop;
        QTimer limit;
        limit.setSingleShot(true);
        QObject::connect(&limit, &QTimer::timeout, &loop, &QEventLoop::quit);
        QObject::connect(w.x(), &st::ui::TerminalTransfer::activeChanged, &loop, [&loop, want](bool active) {
            if (active == want) loop.quit();
        });
        limit.start(ms);
        loop.exec();
        return w.x()->active() == want;
    }
    /// T9: from what ended a transfer (a cancel, a refusal) to the pane being back in terminal mode, whether the cancel
    /// sequence went out, and how long the shell then needs to answer a typed command.
    struct EndProbe {
        QElapsedTimer t;
        QByteArray sent;
        QMetaObject::Connection c;
        explicit EndProbe(Ws& w) {
            t.start();
            c = QObject::connect(w.x(), &st::ui::TerminalTransfer::traffic, w.x(), [this](bool out, const QByteArray& b) {
                if (out) sent += b.right(64);
            });
        }
        ~EndProbe() { QObject::disconnect(c); }
        bool cancelSent() const { return sent.contains(QByteArray(10, char(0x18))); }
    };
    /// Waits for the end, then for the shell's answer to `command` (none if empty); logs XFER-END and checks T9.
    bool checkEnd(Ws& w, EndProbe& p, const char* what, bool expectCancel, const QString& command) {
        if (!waitActive(w, false, 30000)) return false;
        const qint64 toTerminal = p.t.elapsed();
        QElapsedTimer s;
        s.start();
        const bool answered = command.isEmpty() || shell(w, command, 10000);
        qInfo().noquote() << QString("XFER-END %1: terminal mode after %2 ms, cancel sequence sent: %3, shell answered after %4 ms")
                                 .arg(what)
                                 .arg(toTerminal)
                                 .arg(p.cancelSent() ? "yes" : "no")
                                 .arg(command.isEmpty() ? QString("-") : QString::number(s.elapsed()));
        if (toTerminal > 5500) qWarning().noquote() << what << ": back in terminal mode after" << toTerminal << "ms (T9: 5500)";
        if (p.cancelSent() != expectCancel) qWarning().noquote() << what << ": cancel sequence sent:" << p.cancelSent();
        return answered && toTerminal <= 5500 && p.cancelSent() == expectCancel;
    }
    /// Like waitActive, for any condition on the transfer's progress.
    template <typename Pred>
    static bool waitProgress(Ws& w, Pred done, int ms) {
        if (done()) return true;
        QEventLoop loop;
        QTimer limit;
        limit.setSingleShot(true);
        QObject::connect(&limit, &QTimer::timeout, &loop, &QEventLoop::quit);
        QObject::connect(w.x(), &st::ui::TerminalTransfer::progressChanged, &loop, [&] { if (done()) loop.quit(); });
        QObject::connect(w.x(), &st::ui::TerminalTransfer::activeChanged, &loop, [&] { if (done()) loop.quit(); });
        limit.start(ms);
        loop.exec();
        return done();
    }
    /// Waits until the pane received nothing for `quietMs` (at most `maxMs`).
    static void waitQuiet(Ws& w, int quietMs, int maxMs) {
        QElapsedTimer total, quiet;
        total.start();
        quiet.start();
        const auto c = QObject::connect(w.t()->transport(), &st::terminal::TerminalTransport::dataReceived, w.t(),
                                        [&quiet](const QByteArray&) { quiet.restart(); });
        while (quiet.elapsed() < quietMs && total.elapsed() < maxMs) QTest::qWait(50);
        QObject::disconnect(c);
    }
    QByteArray remoteSha(const QString& path, qint64 limit = -1) {
        const QString cmd = limit < 0 ? QString("sha256sum '%1'").arg(path) : QString("head -c %1 '%2' | sha256sum").arg(limit).arg(path);
        return m_srv.exec(cmd).out.left(64);
    }
    static void viaRows() {
        QTest::addColumn<bool>("telnet");
        QTest::newRow("ssh") << false;
        QTest::newRow("telnet") << true;
    }
    QString freshFolder() {
        static int n = 0;
        const QString p = m_dir.filePath(QString("in%1").arg(++n));
        QDir().mkpath(p);
        return p;
    }
    void reportRate(const char* what, qint64 bytes, qint64 ms, qint64 startMs = -1, qint64 engineMs = -1) {
        // Total = from typing the command to the pane being back in terminal mode. Where known: how long until the
        // transfer started, and the engine's own time (first to last protocol byte).
        QString line = QString("XFER-THROUGHPUT %1: %2 MiB in %3 s = %4 MiB/s")
                           .arg(what)
                           .arg(static_cast<double>(bytes) / (1 << 20), 0, 'f', 1)
                           .arg(static_cast<double>(ms) / 1000.0, 0, 'f', 2)
                           .arg(static_cast<double>(bytes) / (1 << 20) / (static_cast<double>(ms) / 1000.0), 0, 'f', 2);
        if (startMs >= 0 && engineMs > 0) {
            line += QString(" [start %1 ms, engine %2 ms = %3 MiB/s, end %4 ms]")
                        .arg(startMs)
                        .arg(engineMs)
                        .arg(static_cast<double>(bytes) / (1 << 20) / (static_cast<double>(engineMs) / 1000.0), 0, 'f', 2)
                        .arg(ms - startMs - engineMs);
        }
        qInfo().noquote() << line;
    }

    /// Remote sz (auto-detected) into a fresh local folder; returns the local path of `name`.
    QString download(Ws& w, const QString& remotePath, const QString& name, qint64 size, const char* label, const QString& szOptions = {}) {
        m_folder = freshFolder();
        QElapsedTimer t;
        t.start();
        // ST_XFER_TRACE=1: the exchange with times (first bytes of each chunk), to locate delays.
        QStringList trace;
        QMetaObject::Connection tracing;
        if (qEnvironmentVariableIsSet("ST_XFER_TRACE")) {
            tracing = connect(w.x(), &st::ui::TerminalTransfer::traffic, this, [&trace, &t](bool out, const QByteArray& b) {
                if (trace.size() < 400) trace << QString("%1 ms %2 %3 (%4)").arg(t.elapsed()).arg(out ? ">" : "<").arg(QString::fromLatin1(b.left(20).toHex(' '))).arg(b.size());
            });
        }
        const auto dumpTrace = qScopeGuard([&] {
            if (tracing) disconnect(tracing);
            if (!trace.isEmpty()) qInfo().noquote() << "XFER-TRACE" << label << "\n" << trace.join('\n');
        });
        w.t()->session()->sendText(QString("sz %1 '%2'\r").arg(szOptions, remotePath));
        if (!waitActive(w, true, 20000)) {
            qWarning().noquote() << label << ": no transfer started within 20 s";
            return {};
        }
        const qint64 startMs = t.elapsed();
        if (!waitActive(w, false, 900000)) {
            qWarning().noquote() << label << ": still running after 900 s," << w.x()->progress().bytesDone << "bytes done";
            return {};
        }
        if (w.x()->progress().state != st::sftp::TransferState::Completed) {
            qWarning().noquote() << "download ended:" << why(w);
            return {};
        }
        reportRate(label, size, t.elapsed(), startMs, w.x()->progress().elapsed.count());
        return QDir(m_folder).filePath(name);
    }
    /// Remote rz (auto-detected) in `remoteDir`, sending `files`.
    bool upload(Ws& w, const QString& remoteDir, const QStringList& files, qint64 size, const char* label, const QString& rzOptions = {}) {
        m_pick = files;
        QElapsedTimer t;
        t.start();
        QStringList trace;
        QMetaObject::Connection tracing;
        if (qEnvironmentVariableIsSet("ST_XFER_TRACE")) {
            tracing = connect(w.x(), &st::ui::TerminalTransfer::traffic, this, [&trace, &t](bool out, const QByteArray& b) {
                if (!out || b.size() < 64) trace << QString("%1 ms %2 %3 (%4)").arg(t.elapsed()).arg(out ? ">" : "<").arg(QString::fromLatin1(b.left(24).toHex(' '))).arg(b.size());
                if (trace.size() > 300) trace.removeFirst();
            });
        }
        const auto dumpTrace = qScopeGuard([&] {
            if (tracing) disconnect(tracing);
            if (!trace.isEmpty()) qInfo().noquote() << "XFER-TRACE" << label << "\n" << trace.join('\n');
        });
        w.t()->session()->sendText(QString("cd '%1' && rz %2; cd\r").arg(remoteDir, rzOptions));
        if (!waitActive(w, true, 20000)) {
            qWarning().noquote() << label << ": no transfer started within 20 s";
            return false;
        }
        const qint64 startMs = t.elapsed();
        if (!waitActive(w, false, 900000)) {
            qWarning().noquote() << label << ": still running after 900 s," << w.x()->progress().bytesDone << "bytes done";
            return false;
        }
        const bool ok = w.x()->progress().state == st::sftp::TransferState::Completed;
        if (!ok) qWarning().noquote() << "upload ended:" << why(w);
        if (ok) reportRate(label, size, t.elapsed(), startMs, w.x()->progress().elapsed.count());
        return ok;
    }

private slots:
    void initTestCase() {
        QString why;
        if (!DockerSshd::available(&why)) QSKIP(qPrintable("lrzsz Docker tests need Docker: " + why));
        QVERIFY(m_dir.isValid());
        m_key = generateKey(m_dir.path(), "xfer_ed25519", "ed25519");
        QVERIFY(m_key);
        m_srv.setTelnet(m_password);
        QVERIFY(m_srv.start(*m_key));
        QVERIFY(m_srv.exec("command -v lsz && command -v lrz && command -v sx && command -v rb").ok());
        m_store = std::make_shared<st::security::InMemoryCredentialStore>();
        auto opened = st::sessions::SessionManager::open(fs::path(m_dir.path().toStdWString()) / L"x.db", m_store);
        QVERIFY(opened.ok());
        m_manager = std::move(opened).value();
        QVERIFY(m_srv.exec("mkdir -p /tmp/x /tmp/up && head -c 1048576 /dev/urandom > /tmp/x/one.bin && head -c 67108864 /dev/urandom > /tmp/x/big.bin"
                           " && printf 'line one\\nline two\\r\\n\\377\\030\\021\\023end' > /tmp/x/tricky.txt").ok());
    }
    void cleanupTestCase() {
        m_srv.stop();
        m_manager.reset();
    }

    // ZMODEM both ways over SSH and over Telnet (control characters escaped there), sha256 compared on both ends.
    void zmodemBothWaysOverSshAndTelnet() {
        for (const bool telnet : {false, true}) {
            auto w = telnet ? openTelnet() : openSsh();
            QVERIFY2(w, telnet ? "telnet login failed" : "ssh failed");
            const char* via = telnet ? "telnet" : "ssh";
            // Download: two files, one of them full of bytes a terminal path likes to translate.
            m_askedNames.clear();
            const QString one = download(*w, "/tmp/x/one.bin' '/tmp/x/tricky.txt", "one.bin", 1 << 20,
                                         telnet ? "zmodem download telnet 1 MiB" : "zmodem download ssh 1 MiB", telnet ? "-e" : "");
            QVERIFY2(!one.isEmpty(), screenText(w->term()).c_str());
            QCOMPARE(m_askedNames, QStringList({"one.bin", "tricky.txt"}));
            QCOMPARE(sha256File(one), remoteSha("/tmp/x/one.bin"));
            QCOMPARE(sha256File(QDir(m_folder).filePath("tricky.txt")), remoteSha("/tmp/x/tricky.txt"));
            // 64 MiB download, then the same file back up to the remote side: a round trip.
            const QString big = download(*w, "/tmp/x/big.bin", "big.bin", 64 << 20, telnet ? "zmodem download telnet 64 MiB" : "zmodem download ssh 64 MiB",
                                         telnet ? "-e" : "");
            QVERIFY(!big.isEmpty());
            QCOMPARE(sha256File(big), remoteSha("/tmp/x/big.bin"));
            const QString dir = QString("/tmp/up/%1").arg(via);
            QVERIFY(m_srv.exec(QString("mkdir -p %1").arg(dir)).ok());
            QVERIFY(upload(*w, dir, QStringList{big}, 64 << 20,
                           telnet ? "zmodem upload telnet 64 MiB" : "zmodem upload ssh 64 MiB", telnet ? "-e" : ""));
            QCOMPARE(remoteSha(dir + "/big.bin"), remoteSha("/tmp/x/big.bin"));
            QVERIFY(shell(*w, "echo usable"));  // the shell is usable afterwards
        }
    }


    // 1 GiB down and back up (sha256 equal at the end), over SSH and over Telnet, with the throughput.
    void oneGibRoundTrip_data() { viaRows(); }
    void oneGibRoundTrip() {
        QFETCH(bool, telnet);
        const QString via = telnet ? "telnet" : "ssh";
        const QString opt = telnet ? "-e" : "";
        QVERIFY(m_srv.exec("test -s /tmp/x/gib.bin || head -c 1073741824 /dev/urandom > /tmp/x/gib.bin").ok());
        auto w = telnet ? openTelnet() : openSsh();
        QVERIFY(w);
        const QByteArray label = ("zmodem download " + via + " 1 GiB").toUtf8();
        const QString local = download(*w, "/tmp/x/gib.bin", "gib.bin", qint64(1) << 30, label.constData(), opt);
        QVERIFY(!local.isEmpty());
        QCOMPARE(sha256File(local), remoteSha("/tmp/x/gib.bin"));
        const QString dir = "/tmp/up/gib-" + via;
        QVERIFY(m_srv.exec(QString("mkdir -p %1 && rm -f %1/*").arg(dir)).ok());
        const QByteArray upLabel = ("zmodem upload " + via + " 1 GiB").toUtf8();
        QVERIFY(upload(*w, dir, {local}, qint64(1) << 30, upLabel.constData(), opt));
        QCOMPARE(remoteSha(dir + "/gib.bin"), remoteSha("/tmp/x/gib.bin"));
        QVERIFY(shell(*w, "echo usable"));
        QFile::remove(local);
        m_srv.exec(QString("rm -f %1/gib.bin").arg(dir));
    }

    // Started from the menu while the remote program waits: YMODEM (sb/rb) and XMODEM (sx/rx), both directions.
    void xAndYmodemFromTheMenu() {
        auto w = openSsh();
        QVERIFY(w);
        // YMODEM download: names and exact sizes from the header.
        m_folder = freshFolder();
        QElapsedTimer t;
        t.start();
        w->t()->session()->sendText("sb -k /tmp/x/one.bin /tmp/x/tricky.txt\r");
        QTest::qWait(800);
        t.restart();
        w->x()->receive(Kind::Ymodem);
        QVERIFY(waitActive(*w, false, 300000));
        QVERIFY2(w->x()->progress().state == st::sftp::TransferState::Completed, qPrintable(why(*w)));
        QCOMPARE(sha256File(QDir(m_folder).filePath("one.bin")), remoteSha("/tmp/x/one.bin"));
        QCOMPARE(sha256File(QDir(m_folder).filePath("tricky.txt")), remoteSha("/tmp/x/tricky.txt"));
        reportRate("ymodem download ssh 1 MiB (1K blocks)", 1 << 20, t.elapsed());
        // YMODEM upload (see lrzszUpload for why the end handshake is an expected failure).
        QVERIFY(m_srv.exec("mkdir -p /tmp/up/y && rm -f /tmp/up/y/*").ok());
        QVERIFY(shell(*w, "cd /tmp/up/y"));
        lrzszUpload(*w, Kind::Ymodem, "rb; cd", "/tmp/up/y/one.bin", "ymodem upload ssh 1 MiB (1K blocks)");
        // XMODEM download (1K blocks with -k): no name, the user chose the file; padding after the data.
        m_saveFile = QDir(m_folder).filePath("x-download.bin");
        t.restart();
        w->t()->session()->sendText("sx -k /tmp/x/one.bin\r");
        QTest::qWait(800);
        t.restart();
        w->x()->receive(Kind::Xmodem);
        QVERIFY(waitActive(*w, false, 300000));
        QVERIFY2(w->x()->progress().state == st::sftp::TransferState::Completed, qPrintable(why(*w)));
        QCOMPARE(sha256File(m_saveFile, 1 << 20), remoteSha("/tmp/x/one.bin"));
        reportRate("xmodem download ssh 1 MiB (1K blocks)", 1 << 20, t.elapsed());
        // XMODEM upload.
        QVERIFY(shell(*w, "cd"));
        lrzszUpload(*w, Kind::Xmodem, "rx -c /tmp/up/x-upload.bin", "/tmp/up/x-upload.bin", "xmodem upload ssh 1 MiB (1K blocks)");
    }

    // A download cancelled half-way keeps its partial; sending again resumes after the CRC of the kept part matched.
    // An upload cancelled half-way is continued by "rz -r" (lrz resumes at its file's size).
    void interruptedTransfersResume_data() { viaRows(); }
    void interruptedTransfersResume() {
        QFETCH(bool, telnet);
        const QString via = telnet ? "telnet" : "ssh";
        const QString opt = telnet ? " -e" : "";
        auto w = telnet ? openTelnet() : openSsh();
        QVERIFY(w);
        m_folder = freshFolder();
        // Download: cancel once 20 MiB arrived.
        w->t()->session()->sendText("sz" + opt + " /tmp/x/big.bin\r");
        QTRY_VERIFY_WITH_TIMEOUT(w->x()->active(), 20000);
        QTRY_VERIFY_WITH_TIMEOUT(w->x()->progress().bytesDone > (20u << 20), 120000);
        {
            EndProbe probe(*w);
            w->x()->cancel();
            QVERIFY(checkEnd(*w, probe, telnet ? "download cancelled here (telnet)" : "download cancelled here (ssh)", true, "echo after-cancel"));
        }
        QCOMPARE(w->x()->progress().state, st::sftp::TransferState::Cancelled);
        const QString partial = QDir(m_folder).filePath(".big.bin.stpart");
        QVERIFY(QFile::exists(partial));
        const qint64 kept = QFileInfo(partial).size();
        QVERIFY(kept > (16 << 20));
        // Again, into the same folder: the kept part is verified (ZCRC) and only the rest travels.
        w->t()->session()->sendText("sz" + opt + " /tmp/x/big.bin\r");
        QTRY_VERIFY_WITH_TIMEOUT(w->x()->active(), 20000);
        QTRY_VERIFY_WITH_TIMEOUT(!w->x()->active(), 300000);
        QVERIFY2(w->x()->progress().state == st::sftp::TransferState::Completed, qPrintable(why(*w)));
        QVERIFY2(w->x()->progress().resumedFrom > 0, "the kept partial was not resumed");
        QVERIFY(w->x()->progress().resumedFrom <= static_cast<std::uint64_t>(kept));
        QCOMPARE(sha256File(QDir(m_folder).filePath("big.bin")), remoteSha("/tmp/x/big.bin"));
        qInfo().noquote() << QString("XFER-RESUME download %3: kept %1 bytes, resumed from %2").arg(kept).arg(w->x()->progress().resumedFrom).arg(via);
        // Upload: cancel half-way, then "rz -r" continues the remote file.
        const QString dir = "/tmp/up/resume-" + via;
        QVERIFY(m_srv.exec(QString("mkdir -p %1 && rm -f %1/*").arg(dir)).ok());
        m_pick = {QDir(m_folder).filePath("big.bin")};
        w->t()->session()->sendText("cd " + dir + " && rz" + opt + "; cd\r");
        QTRY_VERIFY_WITH_TIMEOUT(w->x()->active(), 20000);
        // Kill once the remote file really holds data (what we sent can be far ahead of what lrz wrote: Docker's port
        // proxy and the TCP buffers hold megabytes on the Telnet path).
        auto remoteSize = [&] { return m_srv.exec("stat -c %s " + dir + "/big.bin 2>/dev/null || echo 0").out.trimmed().toLongLong(); };
        QTRY_VERIFY_WITH_TIMEOUT(remoteSize() > (8 << 20), 120000);
        QVERIFY(m_srv.exec("pkill -KILL -x rz || pkill -KILL -x lrz").ok());  // the remote program dies (lrz deletes partials on a cancel)
        {
            EndProbe probe(*w);
            w->x()->cancel();
            QVERIFY(checkEnd(*w, probe, telnet ? "upload cancelled after the receiver was killed (telnet)" : "upload cancelled after the receiver was killed (ssh)", true, {}));
        }
        // What was already on its way when the receiver died reaches the shell as typed text (unsent data was
        // dropped, but not what the SSH channel and the remote pty already held). Once the line is quiet, Ctrl+C
        // clears it, as a user would do.
        waitQuiet(*w, 1500, 30000);
        w->t()->session()->sendBytes("\x03");
        QVERIFY(shell(*w, "stty sane; echo after-upload-kill"));
        const qint64 remoteKept = m_srv.exec("stat -c %s " + dir + "/big.bin").out.trimmed().toLongLong();
        QVERIFY2(remoteKept > 0, qPrintable("lrz kept no partial file: " + QString::fromUtf8(m_srv.exec("ls -la " + dir).out)));
        w->t()->session()->sendText("cd " + dir + " && rz -r" + opt + "; cd\r");
        QTRY_VERIFY_WITH_TIMEOUT(w->x()->active(), 20000);
        QTRY_VERIFY_WITH_TIMEOUT(!w->x()->active(), 300000);
        QVERIFY2(w->x()->progress().state == st::sftp::TransferState::Completed, qPrintable(why(*w)));
        QVERIFY2(w->x()->progress().resumedFrom > 0, "the upload was not resumed");
        QCOMPARE(remoteSha(dir + "/big.bin"), remoteSha("/tmp/x/big.bin"));
        qInfo().noquote() << QString("XFER-RESUME upload %3: remote kept %1 bytes, resumed from %2")
                                 .arg(remoteKept)
                                 .arg(w->x()->progress().resumedFrom)
                                 .arg(via);
    }

    // Hostile streams replayed by the remote shell: a ZCOMMAND is refused and nothing runs; a path in a file name never
    // leaves the chosen folder; garbage after a ZRQINIT does not hang the pane.
    void hostileRemoteStreams_data() { viaRows(); }
    void hostileRemoteStreams() {
        QFETCH(bool, telnet);
        auto w = telnet ? openTelnet() : openSsh();
        QVERIFY(w);
        QVERIFY(m_srv.exec("rm -f /tmp/pwned").ok());
        auto put = [this](const QString& name, const std::string& bytes) {
            const QByteArray b64 = QByteArray::fromStdString(bytes).toBase64();
            return m_srv.exec(QString("echo %1 | base64 -d > /tmp/%2").arg(QString::fromLatin1(b64), name)).ok();
        };
        // 1. ZCOMMAND "touch /tmp/pwned" after the init.
        QVERIFY(put("h1.bin", hexHeader(0) + hexHeader(18 /*ZCOMMAND*/) + subpacket(std::string("touch /tmp/pwned", 16) + '\0', 'k')));
        m_folder = freshFolder();
        w->t()->session()->sendText("stty raw -echo; cat /tmp/h1.bin; timeout 3 cat >/dev/null; stty sane; echo REPLAY_$((0+1))\r");
        QVERIFY(waitActive(*w, true, 20000));
        {
            EndProbe probe(*w);  // the ZCOMMAND follows the init at once: measured from the start
            QVERIFY(checkEnd(*w, probe, telnet ? "ZCOMMAND refused (telnet)" : "ZCOMMAND refused (ssh)", true, {}));
        }
        QCOMPARE(w->x()->progress().state, st::sftp::TransferState::Failed);
        QVERIFY(QString::fromStdString(w->x()->progress().error.message).contains("ZCOMMAND"));
        QVERIFY(!m_srv.exec("test -e /tmp/pwned").ok());
        QTRY_VERIFY_WITH_TIMEOUT(screenContains(w->term(), "REPLAY_1"), 20000);
        QVERIFY(QDir(m_folder).isEmpty());
        QVERIFY(shell(*w, "echo after-zcommand"));
        // 2. A file named "../../../evil.txt": received as "evil.txt" in the chosen folder, nothing outside it.
        QVERIFY(put("h2a.bin", hexHeader(0) + hexHeader(4 /*ZFILE*/, 0, 1) + subpacket(std::string("../../../evil.txt\0" "5 0 0\0", 24), 'k')));
        QVERIFY(put("h2b.bin", hexHeader(10 /*ZDATA*/, 0) + subpacket("EVIL!", 'h') + hexHeader(11 /*ZEOF*/, 5)));
        QVERIFY(put("h2c.bin", hexHeader(8 /*ZFIN*/) + "OO"));
        m_folder = freshFolder();
        m_askedNames.clear();
        w->t()->session()->sendText("stty raw -echo; cat /tmp/h2a.bin; timeout 2 cat >/dev/null; cat /tmp/h2b.bin; timeout 2 cat >/dev/null; cat /tmp/h2c.bin; timeout 1 cat >/dev/null; stty sane; echo REPLAY_$((1+1))\r");
        QVERIFY(waitActive(*w, true, 20000));
        {
            EndProbe probe(*w);  // ends with Done: no cancel sequence (measured from the start: includes the replay's pauses)
            QVERIFY(waitActive(*w, false, 60000));
            QVERIFY2(!probe.cancelSent(), "a completed transfer sent the cancel sequence");
        }
        QVERIFY2(m_askedNames == QStringList({"evil.txt"}), qPrintable(why(*w)));
        QCOMPARE(QDir(m_folder).entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot), QStringList({"evil.txt"}));
        QVERIFY(!QFile::exists(QDir(m_folder).filePath("../evil.txt")));
        QVERIFY(!QFile::exists(QDir(m_folder).filePath("../../evil.txt")));
        QTRY_VERIFY_WITH_TIMEOUT(screenContains(w->term(), "REPLAY_2"), 20000);
        QVERIFY(shell(*w, "echo after-path"));
        // 3. Garbage after a ZRQINIT: the user can always cancel, and the pane is usable again.
        QVERIFY(m_srv.exec("printf '**\\030B00000000000000\\r\\n' > /tmp/h3.bin && head -c 2000000 /dev/urandom >> /tmp/h3.bin").ok());
        m_folder = freshFolder();
        w->t()->session()->sendText("stty raw -echo; cat /tmp/h3.bin; timeout 4 cat >/dev/null; stty sane; echo REPLAY_$((2+1))\r");
        QTRY_VERIFY_WITH_TIMEOUT(w->x()->active(), 20000);
        QTest::qWait(1500);
        {
            EndProbe probe(*w);
            w->x()->cancel();
            QVERIFY(checkEnd(*w, probe, telnet ? "garbage after ZRQINIT, cancelled here (telnet)" : "garbage after ZRQINIT, cancelled here (ssh)", true, {}));
        }
        QVERIFY(QDir(m_folder).entryList(QDir::Files | QDir::NoDotAndDotDot).isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(screenContains(w->term(), "REPLAY_3"), 20000);
        QVERIFY(shell(*w, "echo after-garbage"));
    }
};

QTEST_MAIN(TestXferDocker)
#include "test_xfer_docker.moc"
