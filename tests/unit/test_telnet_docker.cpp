// Phase 10 part 3: Telnet against a real telnetd (busybox telnetd with /bin/login in the Linux test container) running
// real programs, with the same screen checks as test_ssh_realworld: the size from NAWS (also after a resize), vim, less
// and tmux. busybox telnetd, the only telnetd Alpine packages, never asks for TTYPE (TERM stays "dumb"), so the shell
// sets TERM after login; TTYPE itself is verified against the scripted test double (test_telnet). Skips without Docker.
#include <QtTest>
#include <functional>

#include "conn/TelnetTransport.h"
#include "ssh_fixture.h"
#include "terminal/TerminalSession.h"

using namespace st::conn;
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

struct TelnetRig {
    st::terminal::TerminalSession session;
    TelnetTransport transport;
    TelnetRig(TelnetConfig cfg, int cols, int rows)
        : session(st::term::TerminalConfig{cols, rows, 20000}), transport(std::move(cfg)) {
        session.attachTransport(&transport);
        transport.resize({static_cast<std::uint16_t>(cols), static_cast<std::uint16_t>(rows)});
    }
    const st::term::Terminal& term() const { return session.terminal(); }
    void type(const char* text) { session.sendBytes(QByteArray(text)); }
};

}  // namespace

class TestTelnetDocker : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    std::optional<KeyPair> m_key;
    DockerSshd m_srv;
    const QString m_password = QStringLiteral("Tn-%1-pw").arg(QRandomGenerator::global()->generate(), 8, 16, QChar('0'));

    std::unique_ptr<TelnetRig> login(int cols = 100, int rows = 30) {
        TelnetConfig cfg;
        cfg.endpoint.host = "127.0.0.1";
        cfg.endpoint.port = m_srv.telnetPort();
        cfg.terminalType = "xterm-256color";
        auto rig = std::make_unique<TelnetRig>(cfg, cols, rows);
        rig->transport.open();
        if (!waitFor([&] { return screenContains(rig->term(), "login:"); }, 30000)) {
            qWarning() << "no login prompt:" << screenText(rig->term()).c_str();
            return nullptr;
        }
        rig->type("tester\r");
        if (!waitFor([&] { return screenContains(rig->term(), "Password:"); })) return nullptr;
        rig->session.sendBytes(m_password.toUtf8() + "\r");
        rig->type("export PS1='$ ' TERM=xterm-256color; echo READY_$((40+2))\r");
        if (!waitFor([&] { return hasRow(rig->term(), "READY_42"); }, 20000)) {
            qWarning() << "login failed:" << screenText(rig->term()).c_str();
            return nullptr;
        }
        return rig;
    }
    bool run(TelnetRig& rig, const std::string& command, const std::string& expect, int ms = 15000) {
        rig.type((command + "\r").c_str());
        return waitFor([&] { return hasRow(rig.term(), expect); }, ms);
    }

private slots:
    void initTestCase() {
        QString why;
        if (!DockerSshd::available(&why)) QSKIP(qPrintable("Docker Telnet tests need Docker: " + why));
        QVERIFY(m_dir.isValid());
        m_key = generateKey(m_dir.path(), "telnet_ed25519", "ed25519");
        QVERIFY(m_key);
        m_srv.setTelnet(m_password);
        QVERIFY(m_srv.start(*m_key));
        QVERIFY(m_srv.telnetPort() != 0);
    }
    void cleanupTestCase() { m_srv.stop(); }

    void loginTermTypeAndWindowSize() {
        auto rig = login(100, 30);
        QVERIFY(rig);
        QVERIFY(run(*rig, "stty size", "30 100"));  // from NAWS
        rig->session.resize(120, 40);
        QTest::qWait(300);
        QVERIFY(run(*rig, "stty size", "40 120"));  // NAWS again after a resize
        rig->session.resize(80, 24);
        QTest::qWait(300);
        QVERIFY(run(*rig, "stty size", "24 80"));
        QVERIFY(run(*rig, "printf '\\xe4\\xb8\\xad\\xe6\\x96\\x87 ok\\n'", "\xe4\xb8\xad\xe6\x96\x87 ok"));  // 8-bit clean
    }

    void vimWorksOverTelnet() {
        auto rig = login(100, 30);
        QVERIFY(rig);
        QVERIFY(run(*rig, "echo BEFORE_$((7*6))", "BEFORE_42"));
        rig->type("vim -u NONE -N /tmp/securet_telnet_vim.txt\r");
        QVERIFY2(waitFor([&] { return rig->term().alternateScreenActive(); }, 20000), screenText(rig->term()).c_str());
        QVERIFY2(waitFor([&] { return rowText(rig->term(), 1) == "~" && rowText(rig->term(), 28) == "~"; }), screenText(rig->term()).c_str());
        rig->type("ihello from vim");
        rig->session.sendBytes("\x1b");
        QVERIFY2(waitFor([&] { return rowText(rig->term(), 0) == "hello from vim"; }), screenText(rig->term()).c_str());
        rig->type("\x1b" "o");
        rig->type("second line");
        rig->session.sendBytes("\x1b");
        QVERIFY(waitFor([&] { return rowText(rig->term(), 1) == "second line"; }));
        rig->session.resize(80, 24);
        QVERIFY2(waitFor([&] { return rowText(rig->term(), 22) == "~" && rowText(rig->term(), 23).find("~") == std::string::npos; }),
                 screenText(rig->term()).c_str());
        rig->type(":q!\r");
        QVERIFY2(waitFor([&] { return !rig->term().alternateScreenActive(); }), screenText(rig->term()).c_str());
        QVERIFY(waitFor([&] { return hasRow(rig->term(), "BEFORE_42"); }));
    }

    void lessScrollsAndSearches() {
        auto rig = login(100, 30);
        QVERIFY(rig);
        QVERIFY(run(*rig, "seq 1 300 | sed 's/^/Line /' > /tmp/securet_telnet_less.txt; echo FILE_$((6*7))", "FILE_42"));
        rig->type("clear; less /tmp/securet_telnet_less.txt\r");
        QVERIFY2(waitFor([&] { return rig->term().alternateScreenActive() && rowText(rig->term(), 0) == "Line 1"; }), screenText(rig->term()).c_str());
        rig->type(" ");
        QVERIFY2(waitFor([&] { return rowText(rig->term(), 0) != "Line 1" && rowText(rig->term(), 0).rfind("Line ", 0) == 0; }),
                 screenText(rig->term()).c_str());
        rig->type("/Line 150\r");
        QVERIFY2(waitFor([&] { return findRowContaining(rig->term(), "Line 150") >= 0; }), screenText(rig->term()).c_str());
        rig->type("g");
        QVERIFY(waitFor([&] { return rowText(rig->term(), 0) == "Line 1"; }));
        rig->type("q");
        QVERIFY(waitFor([&] { return !rig->term().alternateScreenActive(); }));
    }

    void tmuxSplitDetachAndAttach() {
        auto rig = login(100, 30);
        QVERIFY(rig);
        rig->type("tmux kill-server 2>/dev/null; clear\r");
        rig->type("tmux -f /dev/null new-session -s tn\r");
        QVERIFY2(waitFor([&] { return rig->term().alternateScreenActive() && rowText(rig->term(), 29).find("[tn]") != std::string::npos; }),
                 screenText(rig->term()).c_str());
        QVERIFY(run(*rig, "echo PANE_ONE_$((1+1))", "PANE_ONE_2"));
        rig->session.sendBytes("\x02\"");
        const std::string rule = "\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80\xe2\x94\x80";
        QVERIFY2(waitFor([&] { return findRowContaining(rig->term(), rule) >= 0; }), screenText(rig->term()).c_str());
        const int border = findRowContaining(rig->term(), rule);
        QVERIFY(run(*rig, "echo PANE_TWO_$((2+2))", "PANE_TWO_4"));
        QVERIFY(findRowContaining(rig->term(), "PANE_TWO_4") > border);
        rig->session.sendBytes("\x02" "d");
        QVERIFY2(waitFor([&] { return !rig->term().alternateScreenActive() && screenContains(rig->term(), "[detached"); }),
                 screenText(rig->term()).c_str());
        rig->type("tmux attach -t tn\r");
        QVERIFY2(waitFor([&] { return rig->term().alternateScreenActive() && screenContains(rig->term(), "PANE_TWO_4"); }),
                 screenText(rig->term()).c_str());
        rig->session.resize(80, 24);
        QVERIFY2(waitFor([&] { return rowText(rig->term(), 23).find("[tn]") != std::string::npos; }), screenText(rig->term()).c_str());
        rig->type("tmux kill-server\r");
        QVERIFY(waitFor([&] { return !rig->term().alternateScreenActive(); }));
    }

    void exitEndsTheSessionAsANormalEnd() {
        auto rig = login();
        QVERIFY(rig);
        QSignalSpy ended(&rig->transport, &StreamTransport::ended);
        rig->type("exit\r");
        QTRY_COMPARE_WITH_TIMEOUT(ended.count(), 1, 10000);
        QCOMPARE(ended.at(0).at(0).value<StreamTransport::EndKind>(), StreamTransport::EndKind::RemoteClosedAfterInput);
    }
};

QTEST_MAIN(TestTelnetDocker)
#include "test_telnet_docker.moc"
