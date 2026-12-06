#include "TestSupport.h"

using namespace tt;

class TestAltScreen : public QObject {
    Q_OBJECT

    static TerminalHarness make(int cols = 20, int rows = 5) { return TerminalHarness(cols, rows, 100); }

private slots:
    void enterModifyExitRestoresNormalScreen() {
        auto h = make();
        h.feedScript(R"(hello\r\nworld)");
        const std::string before = h.screenText();
        QVERIFY(!h.term().alternateScreenActive());

        h.feedScript(R"(\e[?1049h)");
        QVERIFY(h.term().alternateScreenActive());
        COMPARE_TEXT(h.screenText(), "\n\n\n\n");  // alternate screen starts blank
        h.feedScript(R"(\e[HALT SCREEN\e[2;1H\e[7mstatus\e[0m)");
        COMPARE_TEXT(h.rowText(0), "ALT SCREEN");

        h.feedScript(R"(\e[?1049l)");
        QVERIFY(!h.term().alternateScreenActive());
        COMPARE_TEXT(h.screenText(), before);
        QCOMPARE(h.term().cursor().row, 1);  // cursor restored
        QCOMPARE(h.term().cursor().col, 5);
    }

    void reenteringClearsAlternateScreen() {
        auto h = make();
        h.feedScript(R"(\e[?1049hfirst\e[?1049l\e[?1049h)");
        COMPARE_TEXT(h.rowText(0), "");
    }

    void mode47KeepsAlternateContentAndCursor() {
        auto h = make();
        h.feedScript(R"(main\e[?47h)");
        COMPARE_TEXT(h.rowText(0), "");
        h.feedScript(R"(\e[1;1Halt\e[?47l)");
        COMPARE_TEXT(h.rowText(0), "main");
        h.feedScript(R"(\e[?47h)");
        COMPARE_TEXT(h.rowText(0), "alt");  // not cleared
    }

    void mode1047ClearsOnExit() {
        auto h = make();
        h.feedScript(R"(main\e[?1047halt\e[?1047l\e[?1047h)");
        COMPARE_TEXT(h.rowText(0), "");
        h.feedScript(R"(\e[?1047l)");
        COMPARE_TEXT(h.rowText(0), "main");
    }

    void mode1048SavesAndRestoresCursorOnly() {
        auto h = make();
        h.feedScript(R"(\e[3;4H\e[?1048h\e[1;1H\e[?1048l)");
        QCOMPARE(h.term().cursor().row, 2);
        QCOMPARE(h.term().cursor().col, 3);
        QVERIFY(!h.term().alternateScreenActive());
    }

    void alternateScreenDoesNotTouchScrollback() {
        TerminalHarness h(10, 3, 100);
        h.feedScript(R"(1\r\n2\r\n3\r\n4)");
        const auto history = h.term().scrollbackSize();
        QVERIFY(history > 0);
        h.feedScript(R"(\e[?1049h)");
        QCOMPARE(h.term().scrollbackSize(), std::size_t{0});  // history is hidden
        for (int i = 0; i < 20; ++i) {
            h.feedScript(R"(line\r\n)");
        }
        h.feedScript(R"(\e[?1049l)");
        QCOMPARE(h.term().scrollbackSize(), history);
        COMPARE_TEXT(h.screenText(), "2\n3\n4");
    }

    void scrollingInAlternateScreenIsNotRecorded() {
        TerminalHarness h(10, 3, 100);
        h.feedScript(R"(\e[?1049h)");
        const auto gen = h.term().scrollbackGeneration();
        h.feedScript(R"(a\r\nb\r\nc\r\nd\r\ne)");
        QCOMPARE(h.term().scrollbackGeneration(), gen);
        QCOMPARE(h.term().scrollbackSize(), std::size_t{0});
    }

    void primaryAndAlternateKeepIndependentScrollRegions() {
        auto h = make();
        h.feedScript(R"(\e[2;4r)");
        h.feedScript(R"(\e[?1049h)");
        QCOMPARE(h.term().screen().scrollTop(), 0);
        QCOMPARE(h.term().screen().scrollBottom(), 4);
        h.feedScript(R"(\e[3;5r\e[?1049l)");
        QCOMPARE(h.term().screen().scrollTop(), 1);
        QCOMPARE(h.term().screen().scrollBottom(), 3);
    }

    void penIsNotLostButContentIsIndependent() {
        auto h = make();
        h.feedScript(R"(\e[31mred\e[?1049h\e[HX\e[?1049l)");
        QCOMPARE(h.cell(0, 0).cp, U'r');
        QCOMPARE(h.cell(0, 0).fg, idx(1));
    }

    void doubleEnterAndDoubleExitAreHarmless() {
        auto h = make();
        h.feedScript(R"(abc\e[?1049h\e[?1049hxyz\e[?1049l\e[?1049l)");
        COMPARE_TEXT(h.rowText(0), "abc");
        QVERIFY(!h.term().alternateScreenActive());
    }

    void callbackReportsSwitches() {
        auto h = make();
        std::string seen;
        h.term().callbacks.screenSwitched = [&](bool alt) { seen += alt ? 'A' : 'N'; };
        h.feedScript(R"(\e[?1049h\e[?1049l\e[?47h\e[?47l)");
        COMPARE_TEXT(seen, "ANAN");
    }

    void lineSourceFollowsActiveScreen() {
        TerminalHarness h(10, 3, 100);
        h.feedScript(R"(1\r\n2\r\n3\r\n4)");
        const auto first = h.term().firstLine();
        QVERIFY(h.term().endLine() - first > 3);
        h.feedScript(R"(\e[?1049h)");
        QCOMPARE(h.term().endLine() - h.term().firstLine(), std::int64_t{3});
    }

    void vimLikeSession() {
        // Representative startup/teardown of a full-screen editor.
        auto h = make(20, 6);
        h.feedScript(R"($ vim file\r\n)");
        h.feedScript(R"(\e[?1049h\e[22;0;0t\e[1;6r\e(B\e[m\e[4l\e[?7h\e[?1h\e=\e[H\e[2J)");
        h.feedScript(R"(\e[1;1Hline one\e[2;1Hline two\e[6;1H\e[7m-- INSERT --\e[m\e[1;5H)");
        COMPARE_TEXT(h.rowText(0), "line one");
        COMPARE_TEXT(h.rowText(5), "-- INSERT --");
        QVERIFY(h.term().mode(Mode::AppCursorKeys));
        h.feedScript(R"(\e[6;1H\e[K\e[?1l\e>\e[?1049l\e[22;0;0t)");
        COMPARE_TEXT(h.rowText(0), "$ vim file");
        QVERIFY(!h.term().mode(Mode::AppCursorKeys));
        VERIFY_INVARIANTS(h.term());
    }
};

QTEST_APPLESS_MAIN(TestAltScreen)
#include "test_altscreen.moc"
