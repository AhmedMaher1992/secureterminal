// Real-world SSH validation: libssh client against a genuine OpenSSH server with the real login shell and real
// full-screen programs (bash, vim, less, nano, tmux, htop). The server is a Linux OpenSSH container
// (tests/ssh/docker, bound to 127.0.0.1) when Docker is running, otherwise Git for Windows' MSYS sshd run unprivileged
// on 127.0.0.1; the suite skips only when neither exists.
//
// Set ST_TEST_CAPTURE_DIR to record the raw bytes each full-screen program sent (input to tests/corpus/real).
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
    DockerSshd m_docker;
    GitSshd m_sshd;
    bool m_useDocker = false;
    std::optional<KeyPair> m_key;

    [[nodiscard]] quint16 port() const { return m_useDocker ? m_docker.port() : m_sshd.port(); }
    [[nodiscard]] QString user() const { return m_useDocker ? DockerSshd::userName() : GitSshd::userName(); }

    // Records the raw output of a full-screen program when ST_TEST_CAPTURE_DIR is set. The file name carries the
    // terminal size the bytes were produced for; endCapture() writes the screen the live session showed at that point,
    // which test_corpus requires a replay of the bytes to reproduce exactly (tests/corpus/real).
    QString m_capturePath;
    void capture(SshRig& rig, const char* name) {
        const QString dir = qEnvironmentVariable("ST_TEST_CAPTURE_DIR");
        if (dir.isEmpty()) return;
        QDir().mkpath(dir);
        m_capturePath = QDir(dir).filePath(QString("%1_%2x%3").arg(name).arg(rig.term().cols()).arg(rig.term().rows()));
        QFile::remove(m_capturePath + ".bin");
        if (!rig.session.startRecording(m_capturePath + ".bin")) qWarning() << "capture failed:" << m_capturePath;
    }
    void endCapture(SshRig& rig) {
        if (m_capturePath.isEmpty()) return;
        // Let the output settle (no new bytes for 500 ms, everything parsed) so the snapshot matches the recording.
        quint64 last = rig.transport.bytesReceived();
        QElapsedTimer quiet;
        quiet.start();
        waitFor([&] {
            if (rig.transport.bytesReceived() != last) {
                last = rig.transport.bytesReceived();
                quiet.restart();
            }
            return quiet.elapsed() > 500 && rig.session.pendingBytes() == 0;
        });
        rig.session.stopRecording();
        QFile snap(m_capturePath + ".screen");
        if (snap.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            const auto& t = rig.term();
            const auto& c = t.cursor();
            snap.write(QString("securet-screen 1\nsize %1x%2\nalternate %3\ncursor %4 %5 %6\n---\n")
                           .arg(t.cols()).arg(t.rows()).arg(t.alternateScreenActive() ? 1 : 0).arg(c.row).arg(c.col)
                           .arg(c.visible ? 1 : 0).toUtf8());
            snap.write(QByteArray::fromStdString(screenText(t)));
        }
        m_capturePath.clear();
    }

    std::unique_ptr<SshRig> login(int cols = 100, int rows = 30, int scrollback = 200000) {
        auto c = localConfig(port(), user(), {{AuthMethodKind::PublicKey, m_key->privatePath.toStdString()}});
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
        if (keygenPath().isEmpty()) {
            QSKIP("ssh-keygen not found: neither the Docker nor the Git for Windows OpenSSH server can be used");
        }
        m_key = generateKey(m_dir.path(), "user_ed25519", "ed25519");
        QVERIFY(m_key);

        QString dockerWhy;
        if (DockerSshd::available(&dockerWhy)) {
            QVERIFY2(m_docker.start(*m_key), "Docker is running but the OpenSSH container did not start");
            m_useDocker = true;
            qInfo() << "server: Linux OpenSSH container" << m_docker.name() << "on 127.0.0.1 port" << m_docker.port();
            return;
        }
        qInfo().noquote() << "Docker unavailable (" + dockerWhy + "); trying Git for Windows' sshd";
        if (gitSshdPath().isEmpty()) {
            QSKIP(qPrintable("no OpenSSH server: Docker unavailable (" + dockerWhy + ") and Git for Windows' sshd not found"));
        }
        if (!m_sshd.start(m_dir.path(), {*m_key})) {
            QSKIP("could not start the local OpenSSH server");
        }
        qInfo() << "server: Git for Windows sshd on port" << m_sshd.port();

        // Git for Windows' MSYS sshd cannot always allocate a PTY (openpty fails with ENOENT in some
        // Windows sessions). That is an environment limitation, not a client bug: skip instead of failing.
        auto c = localConfig(port(), user(), {{AuthMethodKind::PublicKey, m_key->privatePath.toStdString()}});
        c.hostKeyPolicy = HostKeyPolicy::AcceptNew;
        SshRig probe(c, std::make_shared<InMemoryHostKeyStore>());
        probe.transport.open();
        waitFor([&] { return probe.running() || probe.failed(); }, 30000);
        if (probe.failed() && probe.failure && probe.failure->kind == SshErrorKind::PtyFailed) {
            QSKIP("the local OpenSSH server cannot allocate a PTY in this Windows session (MSYS openpty failed)");
        }

        // A PTY can be allocated while Git's MSYS shell still never executes what it is typed (the pty echoes the
        // input, nothing else happens; Windows ssh.exe -tt behaves identically). Detect it once and skip with evidence.
        if (probe.running()) {
            probe.type("echo READY_$((40+2))\r");
            if (!waitFor([&] { return hasRow(probe.term(), "READY_42"); }, 15000)) {
                qWarning().noquote() << "probe: shell did not execute input within 15 s; screen:\n" << QString::fromStdString(screenText(probe.term()));
                QSKIP("the local OpenSSH server allocates a PTY but its MSYS shell never runs typed commands "
                      "(identical with Windows ssh.exe -tt): environment limitation, nothing was validated");
            }
        }
    }

    void cleanupTestCase() {
        m_docker.stop();
        m_sshd.stop();
    }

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
        capture(*rig, "vim");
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
        endCapture(*rig);  // replays need a fixed size: the capture ends before the resize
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
        capture(*rig, "less");
        rig->type("clear; echo FILE_$((6*7)); less /tmp/securet_less.txt\r");  // clear: the capture starts from a known screen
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
        endCapture(*rig);
        QVERIFY(hasRow(rig->term(), "FILE_42"));
    }

    void nanoEditorStartsAndExits() {
        auto rig = login(100, 30);
        QVERIFY(rig);
        capture(*rig, "nano");
        rig->type("clear; TERM=xterm-256color nano /tmp/securet_nano.txt\r");  // clear: the capture starts from a known screen
        QVERIFY2(waitFor([&] { return rig->term().alternateScreenActive() && screenContains(rig->term(), "GNU nano"); }),
                 screenText(rig->term()).c_str());
        rig->type("typed in nano");
        QVERIFY(waitFor([&] { return screenContains(rig->term(), "typed in nano"); }));
        rig->session.sendBytes("\x18");  // Ctrl+X
        QVERIFY(waitFor([&] { return screenContains(rig->term(), "Save modified buffer"); }));
        rig->type("n");
        QVERIFY(waitFor([&] { return !rig->term().alternateScreenActive(); }));
        endCapture(*rig);
        QVERIFY(run(*rig, "echo NANO_DONE_$((3*3))", "NANO_DONE_9"));
    }

    void tmuxSplitDetachAndAttach() {
        auto rig = login(100, 30);
        QVERIFY(rig);
        if (!run(*rig, "command -v tmux >/dev/null && echo HAS_TMUX_$((1+1)) || echo NO_TMUX_$((1+1))", "HAS_TMUX_2", 10000)) {
            QSKIP("tmux is not installed on this server");
        }
        rig->type("tmux kill-server 2>/dev/null; clear\r");
        capture(*rig, "tmux");
        rig->type("tmux -f /dev/null new-session -s st\r");
        // tmux owns the alternate screen and draws its status line on the last row.
        QVERIFY2(waitFor([&] { return rig->term().alternateScreenActive() && rowText(rig->term(), 29).find("[st]") != std::string::npos; }),
                 screenText(rig->term()).c_str());
        QVERIFY(run(*rig, "echo PANE_ONE_$((1+1))", "PANE_ONE_2"));

        rig->session.sendBytes("\x02\"");  // prefix + " : split into top and bottom panes
        // The border is drawn with DEC line drawing (ESC ( 0 q) or UTF-8 box characters; both must end up as U+2500.
        const std::string rule = "\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80";
        QVERIFY2(waitFor([&] { return findRowContaining(rig->term(), rule) >= 0; }), screenText(rig->term()).c_str());
        const int border = findRowContaining(rig->term(), rule);
        QVERIFY(run(*rig, "echo PANE_TWO_$((2+2))", "PANE_TWO_4"));
        QVERIFY2(findRowContaining(rig->term(), "PANE_TWO_4") > border, "the new pane is below the border");
        QVERIFY2(findRowContaining(rig->term(), "PANE_ONE_2") < border, "the first pane kept its content");

        rig->session.sendBytes("\x02" "d");  // detach
        QVERIFY2(waitFor([&] { return !rig->term().alternateScreenActive() && screenContains(rig->term(), "[detached"); }),
                 screenText(rig->term()).c_str());
        QVERIFY(run(*rig, "tmux ls | grep -c '^st:' | sed 's/^/SESSIONS_/'", "SESSIONS_1"));

        rig->type("tmux attach -t st\r");
        QVERIFY2(waitFor([&] {
                     return rig->term().alternateScreenActive() && screenContains(rig->term(), "PANE_ONE_2") &&
                            screenContains(rig->term(), "PANE_TWO_4");
                 }),
                 screenText(rig->term()).c_str());
        // Resize while attached: tmux redraws both panes and its status line for the new size.
        endCapture(*rig);  // replays need a fixed size: the capture ends before the resize
        rig->session.resize(80, 24);
        QVERIFY2(waitFor([&] { return rowText(rig->term(), 23).find("[st]") != std::string::npos; }), screenText(rig->term()).c_str());

        rig->type("tmux kill-server\r");
        QVERIFY2(waitFor([&] { return !rig->term().alternateScreenActive(); }), screenText(rig->term()).c_str());
        QVERIFY(run(*rig, "echo TMUX_GONE_$((5*5))", "TMUX_GONE_25"));
    }

    void htopRendersMetersAndProcessList() {
        auto rig = login(120, 35);
        QVERIFY(rig);
        if (!run(*rig, "command -v htop >/dev/null && echo HAS_HTOP_$((1+1)) || echo NO_HTOP_$((1+1))", "HAS_HTOP_2", 10000)) {
            QSKIP("htop is not installed on this server");
        }
        capture(*rig, "htop");
        rig->type("htop -d 50\r");  // 5 s refresh: the output goes quiet long enough for a capture snapshot
        auto headerRow = [&] {
            for (int r = 0; r < rig->term().rows(); ++r) {
                const std::string t = rowText(rig->term(), r);
                if (t.find("PID") != std::string::npos && t.find("Command") != std::string::npos) return r;
            }
            return -1;
        };
        QVERIFY2(waitFor([&] { return rig->term().alternateScreenActive() && headerRow() >= 0 && screenContains(rig->term(), "Mem["); }),
                 screenText(rig->term()).c_str());
        // The column header is drawn with a background colour (or reverse video) across the full width.
        const auto& header = rig->term().screen().row(headerRow()).cells;
        QVERIFY(header[0].bg != st::term::kDefaultColor || (header[0].attrs & st::term::attr::Inverse) != 0);
        // htop lists itself.
        QVERIFY2(waitFor([&] { return screenContains(rig->term(), "htop -d 50"); }), screenText(rig->term()).c_str());
        endCapture(*rig);  // replays need a fixed size: the capture ends before the resize
        rig->session.resize(100, 30);
        QVERIFY2(waitFor([&] { return headerRow() >= 0 && rowText(rig->term(), 29).find("F10") != std::string::npos; }),
                 screenText(rig->term()).c_str());
        rig->type("q");
        QVERIFY2(waitFor([&] { return !rig->term().alternateScreenActive(); }), screenText(rig->term()).c_str());
        QVERIFY(run(*rig, "echo HTOP_DONE_$((4*4))", "HTOP_DONE_16"));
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
        QElapsedTimer stop;
        stop.start();
        // The shell answers only after everything already received (parse backlog, transport staging, the SSH window in
        // flight) has been parsed. Phase 9 bounds the backlog by time (high-water mark = 250 ms of measured parsing) and
        // made line feeds cheap (ring-buffer screen, allocation-free history push), so the bound holds in every build.
        const bool recovered = run(*rig, "echo YES_STOPPED_$((5+5))", "YES_STOPPED_10", 120000);
        const qint64 answerMs = stop.elapsed();
        const auto afterCtrlC = rig->transport.bytesReceived() - received;
        qInfo() << "yes for 4 s:" << received / (1024 * 1024) << "MB received, max parse backlog" << maxPending / 1024
                << "KB, worst event-loop gap" << maxGap << "ms; after Ctrl+C:" << answerMs << "ms and" << afterCtrlC / 1024
                << "KB more until the shell answered";
        QVERIFY2(recovered, screenText(rig->term()).c_str());
        // Had Ctrl+C not reached `yes`, it would have kept streaming for the whole wait.
        QVERIFY2(afterCtrlC < 8u * 1024 * 1024, "output continued after Ctrl+C: the remote program was not interrupted");
        QVERIFY2(answerMs < 15000, "the shell answered too late after Ctrl+C");
        QVERIFY(received > 1024 * 1024);
        QVERIFY2(maxPending <= 5 * 1024 * 1024, "the parse backlog was not bounded");
#ifdef __SANITIZE_ADDRESS__
        QVERIFY2(maxGap < 500, "the UI stalled during a flood");  // ASan: instrumented build, informational bound
#else
        QVERIFY2(maxGap <= 100, "the UI stalled during a flood");
#endif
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
        auto c = localConfig(port(), user(), {{AuthMethodKind::PublicKey, m_key->privatePath.toStdString()}});
        c.hostKeyPolicy = HostKeyPolicy::Ask;
        SshRig rig(c, std::make_shared<InMemoryHostKeyStore>());
        rig.answers.hostKey = HostKeyDecision::AcceptOnce;
        rig.transport.open();
        QVERIFY(waitFor([&] { return rig.running() || rig.failed(); }, 30000));
        QVERIFY(rig.running());
        // The negotiated host key type is ed25519 (preferred); compare with the server's own key file.
        QCOMPARE(QString::fromStdString(rig.answers.lastHostKeyPrompt.keyType), QString("ssh-ed25519"));
        const QString expected = m_useDocker ? m_docker.hostKeyFingerprint("ed25519")
                                             : keygenFingerprint(QDir(m_dir.path()).filePath("sshd_host_ed25519.pub"));
        QVERIFY(!expected.isEmpty());
        QCOMPARE(QString::fromStdString(rig.answers.lastHostKeyPrompt.sha256), expected);
    }

    void wrongKeyIsRefusedByTheRealServer() {
        auto other = generateKey(m_dir.path(), "not_authorized", "ed25519");
        QVERIFY(other);
        auto c = localConfig(port(), user(), {{AuthMethodKind::PublicKey, other->privatePath.toStdString()}});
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
