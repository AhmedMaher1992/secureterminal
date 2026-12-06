#include "TestSupport.h"

using namespace tt;

// Representative byte streams from common terminal programs, fed straight into
// the engine. None of these programs needs to be installed.
class TestCorpus : public QObject {
    Q_OBJECT
private slots:
    void bashPrompt() {
        TerminalHarness h(80, 24);
        h.feedScript(R"(\e]0;user@host: ~\a\e[?2004h\e[01;32muser@host\e[00m:\e[01;34m~\e[00m$ )");
        COMPARE_TEXT(h.rowText(0), "user@host:~$");
        COMPARE_TEXT(h.term().title(), "user@host: ~");
        QVERIFY(h.term().mode(Mode::BracketedPaste));
        QCOMPARE(h.cell(0, 0).fg, idx(2));
        QVERIFY(h.cell(0, 0).attrs & attr::Bold);
        QCOMPARE(h.cell(0, 10).fg, idx(4));
        QCOMPARE(h.cell(0, 12).fg, kDefaultColor);
        // Enter: bash switches bracketed paste off, runs the command, prints output.
        h.feedScript(R"(ls\r\n\e[?2004l\rfile1  file2\r\n\e]0;user@host: ~\a\e[?2004h\e[01;32muser@host\e[00m$ )");
        COMPARE_TEXT(h.rowText(1), "file1  file2");
        COMPARE_TEXT(h.rowText(2), "user@host$");
    }

    void readlineLineEditing() {
        TerminalHarness h(40, 5);
        h.feedScript("$ echo helo");
        h.feedScript(R"(\b\bllo)");  // backspace over characters and retype
        h.feedScript(R"(\b\e[K)");     // erase to end after backspace
        COMPARE_TEXT(h.rowText(0), "$ echo hell");
        h.feedScript(R"(\r\e[K$ ls -la)");  // history recall
        COMPARE_TEXT(h.rowText(0), "$ ls -la");
        h.feedScript(R"(\e[4Pxx\e[2@yy)");  // delete/insert chars inside the line
        VERIFY_INVARIANTS(h.term());
    }

    void lsWithColors() {
        TerminalHarness h(80, 24);
        h.feedScript(R"(\e[0m\e[01;34mdir\e[0m  \e[01;32mscript.sh\e[0m  \e[0mfile.txt\e[0m\r\n)");
        COMPARE_TEXT(h.rowText(0), "dir  script.sh  file.txt");
        QCOMPARE(h.cell(0, 0).fg, idx(4));
        QCOMPARE(h.cell(0, 5).fg, idx(2));
        QCOMPARE(h.cell(0, 17).fg, kDefaultColor);
    }

    void gitDiff() {
        TerminalHarness h(80, 24);
        h.feedScript(R"(\e[1mdiff --git a/f b/f\e[m\r\n\e[36m@@ -1 +1 @@\e[m\r\n\e[31m-old\e[m\r\n\e[32m+new\e[m\r\n)");
        COMPARE_TEXT(h.rowText(2), "-old");
        QCOMPARE(h.cell(2, 0).fg, idx(1));
        QCOMPARE(h.cell(3, 0).fg, idx(2));
    }

    void progressBarUsingCarriageReturn() {
        TerminalHarness h(40, 3);
        for (int i = 0; i <= 10; ++i) {
            std::string bar = "\r\x1b[K[";
            bar += std::string(static_cast<std::size_t>(i), '#') + std::string(static_cast<std::size_t>(10 - i), '.');
            bar += "] " + std::to_string(i * 10) + "%";
            h.feed(bar);
        }
        COMPARE_TEXT(h.rowText(0), "[##########] 100%");
        QCOMPARE(h.term().cursor().row, 0);
    }

    void unicodeProgressBlocks() {
        TerminalHarness h(40, 3);
        h.feed("50%|█████     | 5/10\r\x1b[K100%|██████████| 10/10");
        COMPARE_TEXT(h.rowText(0), "100%|██████████| 10/10");
    }

    void powerShellPrompt() {
        TerminalHarness h(80, 24);
        h.feedScript(R"(\e[?25l\e[8;120t\e[?1004h\e]0;Windows PowerShell\a\e[HPS C:\\Users\\me> \e[?25h)");
        COMPARE_TEXT(h.rowText(0), "PS C:\\Users\\me>");
        COMPARE_TEXT(h.term().title(), "Windows PowerShell");
        QVERIFY(h.term().cursor().visible);
        QVERIFY(h.term().mode(Mode::FocusReporting));
        // PSReadLine syntax coloring redraws the line in place.
        h.feedScript(R"(\e[?25l\e[1;17H\e[93mGet-Process\e[0m\e[?25h)");
        QCOMPARE(h.cell(0, 16).fg, idx(11));
    }

    void clearCommand() {
        TerminalHarness h(20, 4, 100);
        h.feedScript(R"(a\r\nb\r\nc\r\nd\r\ne)");
        h.feedScript(R"(\e[H\e[2J\e[3J)");
        COMPARE_TEXT(h.screenText(), "\n\n\n");
        QCOMPARE(h.term().scrollbackSize(), std::size_t{0});
    }

    void lessPager() {
        TerminalHarness h(30, 6);
        h.feedScript(R"($ less file\r\n)");
        h.feedScript(R"(\e[?1049h\e[?1h\e=line 1\r\nline 2\r\nline 3\r\nline 4\r\nline 5\r\n\e[7m(END)\e[27m\e[K)");
        COMPARE_TEXT(h.rowText(5), "(END)");
        QVERIFY(h.cell(5, 0).attrs & attr::Inverse);
        QVERIFY(!(h.cell(5, 5).attrs & attr::Inverse));
        // 'q' quits: less clears its last line and leaves the alternate screen.
        h.feedScript(R"(\r\e[K\e[?1l\e>\e[?1049l)");
        COMPARE_TEXT(h.rowText(0), "$ less file");
        COMPARE_TEXT(h.rowText(1), "");
    }

    void topLikeFullScreenUpdate() {
        TerminalHarness h(60, 12);
        h.feedScript(R"(\e[?1049h\e[?1h\e=\e[H\e[2J\e(B\e[m\e[39;49m\e[1;1Htop - 10:00:00 up 1 day\e[K\r\n)");
        h.feedScript(R"(Tasks: 100 total\e[K\r\n\e[K\r\n\e[7m  PID USER      PR  NI    VIRT \e[27m\e[K\r\n)");
        h.feedScript(R"(\e[m\e(B\e[1m    1 root      20   0   10240 \e[m\e[K\r\n)");
        COMPARE_TEXT(h.rowText(0), "top - 10:00:00 up 1 day");
        QVERIFY(h.cell(3, 2).attrs & attr::Inverse);
        // A refresh rewrites rows in place with cursor addressing and EL.
        h.feedScript(R"(\e[H\e[mtop - 10:00:03 up 1 day\e[K\e[2;1HTasks: 101 total\e[K)");
        COMPARE_TEXT(h.rowText(0), "top - 10:00:03 up 1 day");
        COMPARE_TEXT(h.rowText(1), "Tasks: 101 total");
        VERIFY_INVARIANTS(h.term());
    }

    void htopStyleBarsAndMouse() {
        TerminalHarness h(60, 10);
        h.feedScript(R"(\e[?1049h\e[1;10r\e(B\e[m\e[4l\e[?7l\e[H\e[2J\e[?1000h)");
        h.feedScript(R"(\e[1;1H\e[36m  1\e[1m\e[30m[\e[32m|||||\e[1m\e[30m     \e(B\e[m\e[36m]\e[m\e[K)");
        COMPARE_TEXT(h.rowText(0), "  1[|||||     ]");
        QCOMPARE(h.cell(0, 3).fg, idx(0));  // bold + black stays index 0 (no implicit brightening)
        QVERIFY(h.cell(0, 3).attrs & attr::Bold);
        QCOMPARE(h.cell(0, 4).fg, idx(2));
        QVERIFY(h.term().inputModes().mouse == MouseTracking::Normal);
        QVERIFY(!h.term().mode(Mode::AutoWrap));
    }

    void tmuxStartupAndStatusLine() {
        TerminalHarness h(40, 8);
        h.feedScript(R"(\e[?1049h\e[22;0;0t\e[1;8r\e(B\e[m\e[4l\e[?7h\e[H\e[2J\e[?12l\e[?25h\e[?1000h\e[?1002h\e[?1006h\e[>4;2m\e[>c)");
        h.feedScript(R"(\e[8;1H\e[30m\e[42m[0] 0:bash*\e[39;49m\e[K\e[1;1H$ )");
        COMPARE_TEXT(h.rowText(7), "[0] 0:bash*");
        QCOMPARE(h.cell(7, 0).bg, idx(2));
        COMPARE_TEXT(h.rowText(0), "$");
        QVERIFY(h.term().inputModes().mouse == MouseTracking::Button);
        QVERIFY(h.term().inputModes().mouseSgr);
        QVERIFY(!h.term().cursor().blinking);
        // tmux scrolls panes with a scroll region and reverse index.
        h.feedScript(R"(\e[1;7r\e[1;1H\eMnew top\e[8;1H)");
        COMPARE_TEXT(h.rowText(0), "new top");
        COMPARE_TEXT(h.rowText(1), "$");
        VERIFY_INVARIANTS(h.term());
    }

    void nanoLayout() {
        TerminalHarness h(40, 8);
        h.feedScript(R"(\e[?1049h\e[22;0;0t\e[1;8r\e(B\e[m\e[4l\e[?7h\e[39;49m\e[?1h\e=\e[?25l\e[H\e[2J)");
        h.feedScript(R"(\e[1;1H\e[7m  GNU nano 7.2   file.txt\e[39;49m\e[K\e[m\e[2;1Hhello\e[8;1H\e[7m^G\e(B\e[m Help\e[?25h\e[2;6H)");
        COMPARE_TEXT(h.rowText(0), "  GNU nano 7.2   file.txt");
        QVERIFY(h.cell(0, 3).attrs & attr::Inverse);
        QCOMPARE(h.term().cursor().row, 1);
        QCOMPARE(h.term().cursor().col, 5);
    }

    void ncursesBoxDrawing() {
        TerminalHarness h(20, 5);
        h.feedScript(R"(\e[H\e(0lqqqk\r\nx   x\r\nmqqqj\e(B)");
        COMPARE_TEXT(h.rowText(0), "┌───┐");
        COMPARE_TEXT(h.rowText(1), "│   │");
        COMPARE_TEXT(h.rowText(2), "└───┘");
    }

    void cursorPositionRequestFromAProgram() {
        TerminalHarness h(80, 24);
        h.feedScript(R"(\e[5;10H\e[6n)");
        COMPARE_TEXT(h.response(), "\x1b[5;10R");
    }

    void truecolorGradient() {
        TerminalHarness h(40, 3);
        std::string out;
        for (int i = 0; i < 32; ++i) {
            out += "\x1b[48;2;" + std::to_string(i * 8) + ";0;" + std::to_string(255 - i * 8) + "m ";
        }
        out += "\x1b[0m";
        h.feed(out);
        QCOMPARE(h.cell(0, 31).bg, rgbColor(248, 0, 7));
        QCOMPARE(h.cell(0, 0).bg, rgbColor(0, 0, 255));
    }

    void colorPaletteDump() {
        TerminalHarness h(80, 30);
        for (int i = 0; i < 256; ++i) {
            h.feed("\x1b[48;5;" + std::to_string(i) + "m  ");
            if (i % 16 == 15) {
                h.feed("\x1b[0m\r\n");
            }
        }
        QCOMPARE(h.cell(15, 30).bg, idx(255));
        VERIFY_INVARIANTS(h.term());
    }

    void sshMotdWith256Colors() {
        TerminalHarness h(80, 24);
        h.feedScript(R"(\e[38;5;208mWelcome to host\e[0m\r\n\e[48;5;17m\e[38;5;231m  Last login: today  \e[0m\r\n)");
        QCOMPARE(h.cell(0, 0).fg, idx(208));
        QCOMPARE(h.cell(1, 2).bg, idx(17));
    }

    void allCorpusStreamsSurviveByteByByteDelivery() {
        const std::string stream = S(R"(\e]0;t\a\e[?1049h\e[1;24r\e(0lqk\e(B\e[38;2;1;2;3m中文\e[0m\e[2J\e[H\e[?1049l)");
        TerminalHarness whole(30, 6);
        whole.feed(stream);
        TerminalHarness split(30, 6);
        split.feedChunked(stream, 1);
        QCOMPARE(tt::qs(split.screenText()), tt::qs(whole.screenText()));
    }

    // Raw byte streams recorded from real programs (vim, less, nano, tmux, htop) on a Linux OpenSSH server by
    // test_ssh_realworld (ST_TEST_CAPTURE_DIR). Each .bin comes with the .screen the live session displayed when the
    // capture ended; replaying the bytes into a fresh terminal of the same size must reproduce it exactly, whole and
    // split at awkward boundaries.
    void realProgramCaptures_data() {
        QTest::addColumn<QString>("base");
        const QDir dir(QStringLiteral(ST_CORPUS_DIR) + "/real");
        for (const QString& f : dir.entryList({"*.bin"}, QDir::Files, QDir::Name)) {
            QTest::newRow(qPrintable(f)) << dir.filePath(f.chopped(4));
        }
        if (dir.entryList({"*.bin"}, QDir::Files).isEmpty()) {
            QTest::newRow("none") << QString();
        }
    }
    void realProgramCaptures() {
        QFETCH(QString, base);
        if (base.isEmpty()) QSKIP("no captures in tests/corpus/real");
        QFile binFile(base + ".bin");
        QFile screenFile(base + ".screen");
        QVERIFY(binFile.open(QIODevice::ReadOnly));
        QVERIFY(screenFile.open(QIODevice::ReadOnly));
        const QByteArray bytes = binFile.readAll();
        const QList<QByteArray> lines = screenFile.readAll().replace("\r\n", "\n").split('\n');  // tolerate CRLF checkouts
        QVERIFY(lines.size() > 5);
        QCOMPARE(lines[0], QByteArray("securet-screen 1"));
        const QList<QByteArray> size = lines[1].mid(5).split('x');
        const int cols = size.value(0).toInt(), rows = size.value(1).toInt();
        QVERIFY(cols > 0 && rows > 0);
        const bool alternate = lines[2] == "alternate 1";
        const QList<QByteArray> cursor = lines[3].split(' ');
        QCOMPARE(lines[4], QByteArray("---"));

        const std::string stream(bytes.constData(), static_cast<std::size_t>(bytes.size()));
        for (const std::size_t chunk : {std::size_t(0), std::size_t(1), std::size_t(3), std::size_t(4093)}) {
            TerminalHarness h(cols, rows, 1000);
            if (chunk == 0) {
                h.feed(stream);
            } else {
                h.feedChunked(stream, chunk);
            }
            VERIFY_INVARIANTS(h.term());
            QCOMPARE(h.term().alternateScreenActive(), alternate);
            for (int r = 0; r < rows; ++r) {
                const QString expected = QString::fromUtf8(lines.value(5 + r));
                QVERIFY2(tt::qs(h.rowText(r)) == expected,
                         qPrintable(QString("chunk %1, row %2:\n  replay: [%3]\n  live:   [%4]").arg(chunk).arg(r).arg(tt::qs(h.rowText(r)), expected)));
            }
            QCOMPARE(h.term().cursor().row, cursor.value(1).toInt());
            QCOMPARE(h.term().cursor().col, cursor.value(2).toInt());
            QCOMPARE(h.term().cursor().visible, cursor.value(3) == "1");
        }
    }
};

QTEST_APPLESS_MAIN(TestCorpus)
#include "test_corpus.moc"
