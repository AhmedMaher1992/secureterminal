// Real-world SSH validation: libssh client against a genuine OpenSSH server (Git for Windows' sshd, run
// unprivileged on 127.0.0.1) with the real login shell and real full-screen programs. This is the check
// the Phase 1 terminal engine could not do before: bytes produced by vim/less/nano over a real PTY.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <psapi.h>

#include <QtTest>
#include <functional>

#include "ssh_fixture.h"

using namespace st::ssh;
using namespace st::terminal;
using namespace st::security;
using namespace sshtest;

namespace {

bool waitFor(const std::function<bool()>& cond, int ms = 20000) {
    QElapsedTimer t;
    t.start();
    while (!cond() && t.elapsed() < ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(2);
    }
    return cond();
}

bool hasRow(const st::term::Terminal& t, const std::string& exact) {
    for (int r = 0; r < t.rows(); ++r) {
        if (rowText(t, r) == exact) return true;
    }
    return false;
}

int findRowContaining(const st::term::Terminal& t, const std::string& needle) {
    for (int r = 0; r < t.rows(); ++r) {
        if (rowText(t, r).find(needle) != std::string::npos) return r;
    }
    return -1;
}

bool fileExists(const QString& p) { return QFileInfo::exists(p); }

}  // namespace

class TestSshRealWorld : public QObject {
    Q_OBJECT
private:
    QTemporaryDir m_dir;
    GitSshd m_sshd;
    std::optional<KeyPair> m_key;

    std::unique_ptr<SshRig> login(int cols = 100, int rows = 30, int scrollback = 200000) {
        auto c = localConfig(m_sshd.port(), GitSshd::userName(), {{AuthMethodKind::PublicKey, m_key->privatePath.toStdString()}});
        c.hostKeyPolicy = HostKeyPolicy::AcceptNew;
        auto rig = std::make_unique<SshRig>(c, std::make_shared<InMemoryHostKeyStore>(), cols, rows, scrollback);
        rig->transport.open();
        if (!waitFor([&] { return rig->running() || rig->failed(); }, 30000) || !rig->running()) {
            qWarning() << "login failed:" << (rig->failure ? QString::fromStdString(rig->failure->describe()) : QString("timeout"));
            return nullptr;
        }
        rig->type("echo READY_$((40+2))\r");
        if (!waitFor([&] { return hasRow(rig->term(), "READY_42"); }, 30000)) {
            qWarning() << "no shell prompt response; screen:\n" << QString::fromStdString(screenText(rig->term()));
            return nullptr;
        }
        return rig;
    }

    // Runs a command and waits for its marker line (the marker is computed so the echoed command line never matches).
    static bool run(SshRig& rig, const QString& command, const std::string& expectedRow, int ms = 20000) {
        rig.type(command + "\r");
        return waitFor([&] { return hasRow(rig.term(), expectedRow); }, ms);
    }

private slots:
    void initTestCase() {
        qRegisterMetaType<st::terminal::TransportState>();
        qunsetenv("SSH_AUTH_SOCK");
        if (qEnvironmentVariableIsSet("ST_TEST_KEEP_DIR")) {
            m_dir.setAutoRemove(false);  // keep sshd.log for diagnostics
            qInfo() << "test directory:" << m_dir.path();
        }
        if (gitSshdPath().isEmpty() || keygenPath().isEmpty()) {
            QSKIP("Git for Windows' sshd / ssh-keygen not found");
        }
        m_key = generateKey(m_dir.path(), "user_ed25519", "ed25519");
        QVERIFY(m_key);
        if (!m_sshd.start(m_dir.path(), {*m_key})) {
            QSKIP("could not start the local OpenSSH server");
        }
        qInfo() << "OpenSSH test server on port" << m_sshd.port();

        // Git for Windows' MSYS sshd cannot always allocate a PTY (openpty fails with ENOENT in some
        // Windows sessions). That is an environment limitation, not a client bug: skip instead of failing.
        auto c = localConfig(m_sshd.port(), GitSshd::userName(), {{AuthMethodKind::PublicKey, m_key->privatePath.toStdString()}});
        c.hostKeyPolicy = HostKeyPolicy::AcceptNew;
        SshRig probe(c, std::make_shared<InMemoryHostKeyStore>());
        probe.transport.open();
        waitFor([&] { return probe.running() || probe.failed(); }, 30000);
        if (probe.failed() && probe.failure && probe.failure->kind == SshErrorKind::PtyFailed) {
            QSKIP("the local OpenSSH server cannot allocate a PTY in this Windows session (MSYS openpty failed)");
        }

        // Phase 5 diagnostics. A PTY can be allocated while Git's MSYS shell still never executes what it is typed
        // (the pty echoes the input, nothing else happens). The stock Windows `ssh.exe -tt` behaves identically against
        // this server, so it is the server environment, not the client. Detect it once, up front, instead of letting
        // every test burn its 30 s timeouts (this made the suite exceed 20 minutes), and skip with the evidence.
        if (probe.running()) {
            probe.type("echo READY_$((40+2))\r");
            if (!waitFor([&] { return hasRow(probe.term(), "READY_42"); }, 15000)) {
                qWarning().noquote() << "probe: shell did not execute input within 15 s; screen:\n" << QString::fromStdString(screenText(probe.term()));
                QSKIP("the local OpenSSH server allocates a PTY but its MSYS shell never runs typed commands "
                      "(identical with Windows ssh.exe -tt): environment limitation, nothing was validated");
            }
        }
    }

    void cleanupTestCase() { m_sshd.stop(); }

    void realOpenSshServerLoginAndShell() {
        auto rig = login();
        QVERIFY(rig);
        QVERIFY(rig->sawState(SshState::Running));
        QVERIFY(run(*rig, "echo $TERM", "xterm-256color"));
        QVERIFY(run(*rig, "stty size", "30 100"));
    }

    void ptyResizeIsSeenByTheShell() {
        auto rig = login(100, 30);
        QVERIFY(rig);
        rig->session.resize(120, 40);
        QTest::qWait(300);
        QVERIFY(run(*rig, "stty size", "40 120"));
        for (int i = 0; i < 60; ++i) rig->session.resize(60 + i, 20 + i % 20);  // a window drag
        rig->session.resize(80, 24);
        QTest::qWait(300);
        QVERIFY(run(*rig, "stty size", "24 80"));
        QVERIFY2(rig->transport.resizeCallCount() <= 8, "resize requests must be coalesced");
    }

    void unicodeAndColorsFromARealShell() {
        auto rig = login();
        QVERIFY(rig);
        rig->type("printf '\\xe4\\xb8\\xad\\xe6\\x96\\x87 \\xd9\\x85\\xd8\\xb1\\xd8\\xad\\xd8\\xa8\\xd8\\xa7 \\xf0\\x9f\\x98\\x80 \\xed\\x95\\x9c\\xea\\xb5\\xad\\xec\\x96\\xb4\\n'\r");
        QVERIFY(waitFor([&] { return hasRow(rig->term(), "\xe4\xb8\xad\xe6\x96\x87 \xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7 \xf0\x9f\x98\x80 \xed\x95\x9c\xea\xb5\xad\xec\x96\xb4"); }));

        rig->type("printf '\\033[31mRED\\033[0m \\033[38;2;255;128;0mRGB\\033[0m \\033[48;5;21mBLU\\033[0m\\n'\r");
        QVERIFY(waitFor([&] { return hasRow(rig->term(), "RED RGB BLU"); }));
        const int row = findRowContaining(rig->term(), "RED RGB BLU");
        const auto& cells = rig->term().screen().row(row).cells;
        QCOMPARE(st::term::colorKind(cells[0].fg), st::term::ColorKind::Indexed);
        QCOMPARE(int(st::term::colorIndex(cells[0].fg)), 1);
        QCOMPARE(cells[4].fg, st::term::rgbColor(255, 128, 0));
        QCOMPARE(cells[8].bg, st::term::indexedColor(21));
    }

    void ctrlCInterruptsARunningCommand() {
        auto rig = login();
        QVERIFY(rig);
        rig->type("sleep 120\r");
        QTest::qWait(700);
        rig->session.sendBytes(QByteArray(1, '\x03'));
        QElapsedTimer t;
        t.start();
        QVERIFY(run(*rig, "echo AFTER_$((2+3))", "AFTER_5", 8000));  // the shell is responsive again: sleep was interrupted
        qInfo() << "Ctrl+C took effect within" << t.elapsed() << "ms";
    }

    void vimWorksOverSsh() {
        auto rig = login(100, 30);
        QVERIFY(rig);
        QVERIFY(run(*rig, "echo BEFORE_$((7*6))", "BEFORE_42"));
        rig->type("vim -u NONE -N /tmp/securet_vim_test.txt\r");
        QVERIFY2(waitFor([&] { return rig->term().alternateScreenActive(); }, 20000), screenText(rig->term()).c_str());
        QVERIFY2(waitFor([&] { return rowText(rig->term(), 1) == "~" && rowText(rig->term(), 28) == "~"; }), screenText(rig->term()).c_str());
        qInfo() << "vim: alternate screen active =" << rig->term().alternateScreenActive();

        rig->type("ihello from vim");
        rig->session.sendBytes("\x1b");
        QVERIFY2(waitFor([&] { return rowText(rig->term(), 0) == "hello from vim"; }), screenText(rig->term()).c_str());

        rig->type("\x1b" "o");  // open a line: vim redraws and scrolls nothing
        rig->type("second line");
        rig->session.sendBytes("\x1b");
        QVERIFY(waitFor([&] { return rowText(rig->term(), 1) == "second line"; }));

        // Resize while the full-screen program runs: vim must redraw for the new geometry.
        rig->session.resize(80, 24);
        QVERIFY2(waitFor([&] { return rowText(rig->term(), 22) == "~" && rowText(rig->term(), 23).find("~") == std::string::npos; }),
                 screenText(rig->term()).c_str());
        QVERIFY(rig->term().alternateScreenActive());

        rig->type(":q!\r");
        QVERIFY2(waitFor([&] { return !rig->term().alternateScreenActive(); }), screenText(rig->term()).c_str());
        QVERIFY(waitFor([&] { return hasRow(rig->term(), "BEFORE_42"); }));  // the normal screen is restored
        QVERIFY(run(*rig, "echo SHELL_BACK_$((1+1))", "SHELL_BACK_2"));
    }

    void lessScrollsAndSearches() {
        auto rig = login(100, 30);
        QVERIFY(rig);
        QVERIFY(run(*rig, "seq 1 300 | sed 's/^/Line /' > /tmp/securet_less.txt; echo FILE_$((6*7))", "FILE_42"));
        rig->type("less /tmp/securet_less.txt\r");
        QVERIFY2(waitFor([&] { return rig->term().alternateScreenActive() && rowText(rig->term(), 0) == "Line 1"; }), screenText(rig->term()).c_str());
        rig->type(" ");  // page down
        QVERIFY2(waitFor([&] { return rowText(rig->term(), 0) != "Line 1" && rowText(rig->term(), 0).rfind("Line ", 0) == 0; }),
                 screenText(rig->term()).c_str());
        rig->type("/Line 150\r");
        QVERIFY2(waitFor([&] { return findRowContaining(rig->term(), "Line 150") >= 0 && rowText(rig->term(), 0) != "Line 1"; }),
                 screenText(rig->term()).c_str());
        rig->type("g");  // back to the top
        QVERIFY(waitFor([&] { return rowText(rig->term(), 0) == "Line 1"; }));
        rig->type("q");
        QVERIFY(waitFor([&] { return !rig->term().alternateScreenActive(); }));
        QVERIFY(hasRow(rig->term(), "FILE_42"));
    }

    void nanoEditorStartsAndExits() {
        auto rig = login(100, 30);
        QVERIFY(rig);
        rig->type("TERM=xterm-256color nano /tmp/securet_nano.txt\r");
        QVERIFY2(waitFor([&] { return rig->term().alternateScreenActive() && screenContains(rig->term(), "GNU nano"); }),
                 screenText(rig->term()).c_str());
        rig->type("typed in nano");
        QVERIFY(waitFor([&] { return screenContains(rig->term(), "typed in nano"); }));
        rig->session.sendBytes("\x18");  // Ctrl+X
        QVERIFY(waitFor([&] { return screenContains(rig->term(), "Save modified buffer"); }));
        rig->type("n");
        QVERIFY(waitFor([&] { return !rig->term().alternateScreenActive(); }));
        QVERIFY(run(*rig, "echo NANO_DONE_$((3*3))", "NANO_DONE_9"));
    }

    void yesFloodIsThrottledAndTerminatedPromptly() {
        auto rig = login();
        QVERIFY(rig);
        rig->type("yes\r");
        QElapsedTimer timer;
        timer.start();
        qint64 maxGap = 0, last = 0, maxPending = 0;
        while (timer.elapsed() < 4000) {  // never let it run for long
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            maxPending = std::max<qint64>(maxPending, rig->session.pendingBytes());
            const qint64 now = timer.elapsed();
            maxGap = std::max(maxGap, now - last);
            last = now;
        }
        const auto received = rig->transport.bytesReceived();
        rig->session.sendBytes(QByteArray(1, '\x03'));
        QVERIFY(run(*rig, "echo YES_STOPPED_$((5+5))", "YES_STOPPED_10", 15000));
        qInfo() << "yes for 4 s:" << received / (1024 * 1024) << "MB received, max parse backlog" << maxPending / 1024
                << "KB, worst event-loop gap" << maxGap << "ms";
        QVERIFY(received > 1024 * 1024);
        QVERIFY2(maxPending < 16 * 1024 * 1024, "the parse backlog was not bounded");
        QVERIFY2(maxGap < 1500, "the UI stalled during a flood");
    }

    void largeOutputFromARealShell() {
        auto rig = login(120, 40);
        QVERIFY(rig);
        PROCESS_MEMORY_COUNTERS before{};
        GetProcessMemoryInfo(GetCurrentProcess(), &before, sizeof before);
        QElapsedTimer t;
        t.start();
        rig->type("seq 1 500000; echo SEQ_DONE_$((8+1))\r");
        QVERIFY(waitFor([&] { return hasRow(rig->term(), "SEQ_DONE_9"); }, 120000));
        PROCESS_MEMORY_COUNTERS after{};
        GetProcessMemoryInfo(GetCurrentProcess(), &after, sizeof after);
        qInfo() << "seq 1 500000 over SSH:" << t.elapsed() << "ms,"
                << "history" << rig->term().scrollbackSize() << "lines, working set +"
                << (static_cast<qint64>(after.WorkingSetSize) - static_cast<qint64>(before.WorkingSetSize)) / (1024 * 1024) << "MB";
        QVERIFY(rig->term().scrollbackSize() >= 190000);
    }

    void exitingTheShellClosesTheSession() {
        auto rig = login();
        QVERIFY(rig);
        rig->type("exit 7\r");
        QVERIFY(waitFor([&] { return rig->closed() || rig->failed(); }, 15000));
        QVERIFY(rig->closed());
        QCOMPARE(rig->exitStatus, 7);
        QVERIFY(rig->transport.waitForStopped(3000));
    }

    void serverKeyPresentedMatchesSshKeygen() {
        auto c = localConfig(m_sshd.port(), GitSshd::userName(), {{AuthMethodKind::PublicKey, m_key->privatePath.toStdString()}});
        c.hostKeyPolicy = HostKeyPolicy::Ask;
        SshRig rig(c, std::make_shared<InMemoryHostKeyStore>());
        rig.answers.hostKey = HostKeyDecision::AcceptOnce;
        rig.transport.open();
        QVERIFY(waitFor([&] { return rig.running() || rig.failed(); }, 30000));
        QVERIFY(rig.running());
        // The negotiated host key type is ed25519 (preferred); compare with the server's own key file.
        QCOMPARE(QString::fromStdString(rig.answers.lastHostKeyPrompt.keyType), QString("ssh-ed25519"));
        QCOMPARE(QString::fromStdString(rig.answers.lastHostKeyPrompt.sha256),
                 keygenFingerprint(QDir(m_dir.path()).filePath("sshd_host_ed25519.pub")));
    }

    void wrongKeyIsRefusedByTheRealServer() {
        auto other = generateKey(m_dir.path(), "not_authorized", "ed25519");
        QVERIFY(other);
        auto c = localConfig(m_sshd.port(), GitSshd::userName(), {{AuthMethodKind::PublicKey, other->privatePath.toStdString()}});
        c.hostKeyPolicy = HostKeyPolicy::AcceptNew;
        SshRig rig(c, std::make_shared<InMemoryHostKeyStore>());
        rig.transport.open();
        QVERIFY(waitFor([&] { return rig.failed(); }, 30000));
        QVERIFY2(rig.failure->kind == SshErrorKind::AuthenticationFailed || rig.failure->kind == SshErrorKind::NoAuthMethods,
                 std::string(toString(rig.failure->kind)).c_str());
    }
};

QTEST_MAIN(TestSshRealWorld)
#include "test_ssh_realworld.moc"
