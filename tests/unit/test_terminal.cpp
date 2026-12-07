#include "TestSupport.h"

using namespace tt;

class TestTerminal : public QObject {
    Q_OBJECT

    static TerminalHarness make(int cols = 10, int rows = 5) { return TerminalHarness(cols, rows, 100); }

private slots:
    // ---------------------------------------------------------------- text
    void helloWorld() {
        TerminalHarness h(80, 24);
        h.feed("Hello World");
        COMPARE_TEXT(h.rowText(0), "Hello World");
        QCOMPARE(h.term().cursor().col, 11);
        QCOMPARE(h.term().cursor().row, 0);
    }

    void crLfMovesToNextLine() {
        auto h = make();
        h.feedScript(R"(ab\r\ncd)");
        COMPARE_TEXT(h.rowText(0), "ab");
        COMPARE_TEXT(h.rowText(1), "cd");
    }

    void linefeedKeepsColumnUnlessNewLineMode() {
        auto h = make();
        h.feedScript(R"(ab\ncd)");
        COMPARE_TEXT(h.rowText(1), "  cd");
        auto g = make();
        g.feedScript(R"(\e[20hab\ncd)");
        COMPARE_TEXT(g.rowText(1), "cd");
    }

    void backspaceAndTabs() {
        TerminalHarness h(40, 3);
        h.feedScript(R"(abc\b\bX\tY)");
        COMPARE_TEXT(h.rowText(0), "aXc     Y");
        h.feedScript(R"(\r\e[3g\tZ)");  // clear all tab stops: tab goes to the last column
        QCOMPARE(h.term().cursor().col, 39);
    }

    void tabStopControl() {
        TerminalHarness h(40, 3);
        h.feedScript(R"(\e[4G\eH\r\t)");  // set a stop at column 3
        QCOMPARE(h.term().cursor().col, 3);
        h.feedScript(R"(\r\e[0g\t)");     // clearing the stop at column 0 leaves column 3 intact
        QCOMPARE(h.term().cursor().col, 3);
        h.feedScript(R"(\e[0g\r\t)");     // clear the stop at column 3: next stop is column 8
        QCOMPARE(h.term().cursor().col, 8);
        h.feedScript(R"(\e[2Z)");         // back tab twice
        QCOMPARE(h.term().cursor().col, 0);
    }

    // -------------------------------------------------------------- cursor
    void cursorPosition() {
        auto h = make();
        h.feedScript(R"(\e[3;4HX)");
        QCOMPARE(h.cell(2, 3).cp, U'X');
        h.feedScript(R"(\e[H)");
        QCOMPARE(h.term().cursor().row, 0);
        QCOMPARE(h.term().cursor().col, 0);
        h.feedScript(R"(\e[2;5f)");
        QCOMPARE(h.term().cursor().row, 1);
        QCOMPARE(h.term().cursor().col, 4);
    }

    void cursorMovementIsClampedToScreen() {
        auto h = make();
        h.feedScript(R"(\e[99;99H)");
        QCOMPARE(h.term().cursor().row, 4);
        QCOMPARE(h.term().cursor().col, 9);
        h.feedScript(R"(\e[99A\e[99D)");
        QCOMPARE(h.term().cursor().row, 0);
        QCOMPARE(h.term().cursor().col, 0);
        h.feedScript(R"(\e[99B\e[99C)");
        QCOMPARE(h.term().cursor().row, 4);
        QCOMPARE(h.term().cursor().col, 9);
    }

    void relativeCursorMovement() {
        auto h = make();
        h.feedScript(R"(\e[2B\e[3C)");
        QCOMPARE(h.term().cursor().row, 2);
        QCOMPARE(h.term().cursor().col, 3);
        h.feedScript(R"(\e[A\e[2D)");
        QCOMPARE(h.term().cursor().row, 1);
        QCOMPARE(h.term().cursor().col, 1);
        h.feedScript(R"(\e[0C)");  // 0 means 1
        QCOMPARE(h.term().cursor().col, 2);
    }

    void nextAndPreviousLine() {
        auto h = make();
        h.feedScript(R"(\e[2;5H\e[2E)");
        QCOMPARE(h.term().cursor().row, 3);
        QCOMPARE(h.term().cursor().col, 0);
        h.feedScript(R"(\e[3;5H\e[F)");
        QCOMPARE(h.term().cursor().row, 1);
        QCOMPARE(h.term().cursor().col, 0);
    }

    void absoluteColumnAndRow() {
        auto h = make();
        h.feedScript(R"(\e[4G)");
        QCOMPARE(h.term().cursor().col, 3);
        h.feedScript(R"(\e[3d)");
        QCOMPARE(h.term().cursor().row, 2);
        h.feedScript(R"(\e[6`)");
        QCOMPARE(h.term().cursor().col, 5);
    }

    void saveAndRestoreCursor() {
        auto h = make();
        h.feedScript(R"(\e[3;4H\e[31m\e7\e[1;1H\e[0m\e8X)");
        QCOMPARE(h.cell(2, 3).cp, U'X');
        QCOMPARE(h.cell(2, 3).fg, idx(1));
        h.feedScript(R"(\e[2;2H\e[s\e[5;5H\e[uY)");
        QCOMPARE(h.cell(1, 1).cp, U'Y');
    }

    void restoreWithoutSaveGoesHome() {
        auto h = make();
        h.feedScript(R"(\e[3;4H\e8)");
        QCOMPARE(h.term().cursor().row, 0);
        QCOMPARE(h.term().cursor().col, 0);
    }

    // Phase 8b: the profile's cursor style is what DECSCUSR 0 and RIS return to; explicit styles still win.
    void profileDefaultCursorStyle() {
        auto h = make();
        h.term().setDefaultCursorStyle(CursorShape::Bar, false);
        QVERIFY(h.term().cursor().shape == CursorShape::Bar);
        QVERIFY(!h.term().cursor().blinking);
        QVERIFY(!h.term().mode(Mode::CursorBlink));
        h.feedScript(R"(\e[3 q)");
        QVERIFY(h.term().cursor().shape == CursorShape::Underline);
        QVERIFY(h.term().cursor().blinking);
        h.feedScript(R"(\e[0 q)");
        QVERIFY(h.term().cursor().shape == CursorShape::Bar);
        QVERIFY(!h.term().cursor().blinking);
        h.feedScript(R"(\e[1 q)");  // 1 is explicitly "blinking block", not the default
        QVERIFY(h.term().cursor().shape == CursorShape::Block);
        h.feedScript(R"(\ec)");  // RIS
        QVERIFY(h.term().cursor().shape == CursorShape::Bar);
        QVERIFY(!h.term().cursor().blinking);
    }

    // Phase 8b: rows leaving the top of the primary screen are reported (plain-text transcripts), with soft wraps.
    void scrolledOutRowsAreReported() {
        TerminalHarness h(10, 3, 0);  // no history at all: transcripts must not depend on scrollback size
        std::vector<std::pair<std::string, bool>> out;
        h.term().callbacks.lineScrolledOut = [&](std::span<const Cell> cells, bool wrapped) {
            std::string t;
            for (const Cell& c : cells) {
                if (!c.isContinuation()) appendCellText(t, c, h.term().clusters());
            }
            while (!t.empty() && t.back() == ' ') t.pop_back();
            out.emplace_back(t, wrapped);
        };
        h.feedScript(R"(one\r\ntwo\r\n0123456789ab\r\n)");
        QCOMPARE(out.size(), std::size_t(2));
        QCOMPARE(QString::fromStdString(out[0].first), QString("one"));
        QVERIFY(!out[0].second);
        QCOMPARE(QString::fromStdString(out[1].first), QString("two"));
        h.feedScript(R"(\e[2S)");  // CSI S scrolls the soft-wrapped pair out
        QCOMPARE(out.size(), std::size_t(4));
        QCOMPARE(QString::fromStdString(out[2].first), QString("0123456789"));
        QVERIFY(out[2].second);
        QCOMPARE(QString::fromStdString(out[3].first), QString("ab"));
        // A scroll region not at the top (vim, less) and the alternate screen report nothing.
        h.feedScript(R"(\e[2;3r\e[3;1Hx\r\ny\r\nz\e[r)");
        QCOMPARE(out.size(), std::size_t(4));
        h.feedScript(R"(\e[?1049h\r\n\r\n\r\n\r\n\e[?1049l)");
        QCOMPARE(out.size(), std::size_t(4));
    }

    void cursorStyleAndVisibility() {
        auto h = make();
        h.feedScript(R"(\e[5 q)");
        QVERIFY(h.term().cursor().shape == CursorShape::Bar);
        QVERIFY(h.term().cursor().blinking);
        h.feedScript(R"(\e[4 q)");
        QVERIFY(h.term().cursor().shape == CursorShape::Underline);
        QVERIFY(!h.term().cursor().blinking);
        h.feedScript(R"(\e[2 q)");
        QVERIFY(h.term().cursor().shape == CursorShape::Block);
        h.feedScript(R"(\e[?25l)");
        QVERIFY(!h.term().cursor().visible);
        h.feedScript(R"(\e[?25h)");
        QVERIFY(h.term().cursor().visible);
        h.feedScript(R"(\e[?12l)");
        QVERIFY(!h.term().cursor().blinking);
    }

    // ---------------------------------------------------------------- wrap
    void autoWrapIsDeferred() {
        auto h = make();
        h.feed("0123456789");
        QCOMPARE(h.term().cursor().row, 0);
        QCOMPARE(h.term().cursor().col, 9);
        QVERIFY(h.term().cursor().pendingWrap);
        h.feed("A");
        QCOMPARE(h.term().cursor().row, 1);
        QCOMPARE(h.term().cursor().col, 1);
        QVERIFY(h.term().screen().row(0).wrapped);
        COMPARE_TEXT(h.rowText(1), "A");
    }

    void carriageReturnCancelsPendingWrap() {
        auto h = make();
        h.feedScript(R"(0123456789\rX)");
        COMPARE_TEXT(h.rowText(0), "X123456789");
        QCOMPARE(h.term().cursor().row, 0);
    }

    void autoWrapCanBeDisabled() {
        auto h = make();
        h.feedScript(R"(\e[?7l0123456789ABC)");
        COMPARE_TEXT(h.rowText(0), "012345678C");
        COMPARE_TEXT(h.rowText(1), "");
        h.feedScript(R"(\e[?7h)");
        QVERIFY(h.term().mode(Mode::AutoWrap));
    }

    // ------------------------------------------------------------- scrolling
    void scrollingPushesLinesToHistory() {
        auto h = make(10, 3);
        h.feedScript(R"(1\r\n2\r\n3\r\n4\r\n5)");
        COMPARE_TEXT(h.screenText(), "3\n4\n5");
        QCOMPARE(h.term().scrollbackSize(), std::size_t{2});
        COMPARE_TEXT(h.lineText(h.term().firstLine()), "1");
        COMPARE_TEXT(h.lineText(h.term().firstLine() + 1), "2");
    }

    void indexNextLineReverseIndex() {
        auto h = make(10, 3);
        h.feedScript(R"(a\r\nb\r\nc\eMX)");  // RI moves up one row
        QCOMPARE(h.cell(1, 1).cp, U'X');
        h.feedScript(R"(\e[1;1H\eMZ)");  // RI at the top scrolls down
        COMPARE_TEXT(h.rowText(0), "Z");
        COMPARE_TEXT(h.rowText(1), "a");
        h.feedScript(R"(\e[3;1H\eDQ)");  // IND at the bottom scrolls up
        COMPARE_TEXT(h.rowText(2), "Q");
        h.feedScript(R"(\eE!)");  // NEL
        QCOMPARE(h.term().cursor().col, 1);
    }

    // The screen is a ring: whole-screen scrolls move its base. Everything that addresses rows (scroll regions,
    // reverse index, insert/delete lines, resize, history) must see logical rows after the base moved.
    void ringBaseIsInvisibleToEveryRowOperation() {
        TerminalHarness h(10, 4, 100);
        h.feedScript(R"(1\r\n2\r\n3\r\n4\r\n5\r\n6)");  // two whole-screen scrolls
        COMPARE_TEXT(h.rowText(0), "3");
        COMPARE_TEXT(h.rowText(3), "6");
        QCOMPARE(h.term().scrollbackSize(), std::size_t{2});
        h.feedScript(R"(\e[2;3r\e[3;1H\n)");  // scroll region 2-3, line feed on its bottom row
        COMPARE_TEXT(h.rowText(0), "3");
        COMPARE_TEXT(h.rowText(1), "5");
        COMPARE_TEXT(h.rowText(2), "");
        COMPARE_TEXT(h.rowText(3), "6");
        QCOMPARE(h.term().scrollbackSize(), std::size_t{2});  // partial regions never feed history
        h.feedScript(R"(\e[r\e[1;1H\eM)");  // reset region, reverse index at the top: whole-screen scroll down
        COMPARE_TEXT(h.rowText(0), "");
        COMPARE_TEXT(h.rowText(1), "3");
        COMPARE_TEXT(h.rowText(3), "");
        h.feedScript(R"(\e[4;1H\n\n\e[2S)");  // two line feeds and CSI 2 S at the bottom
        COMPARE_TEXT(h.rowText(0), "");
        COMPARE_TEXT(h.rowText(1), "");
        h.feedScript(R"(\e[1;1HA\e[2;1HB\e[3;1HC\e[4;1HD\e[2;1H\e[L)");  // insert a line inside the ring
        COMPARE_TEXT(h.rowText(0), "A");
        COMPARE_TEXT(h.rowText(1), "");
        COMPARE_TEXT(h.rowText(2), "B");
        COMPARE_TEXT(h.rowText(3), "C");
        h.term().resize(12, 4);  // a resize after the base moved keeps the logical order
        COMPARE_TEXT(h.rowText(0), "A");
        COMPARE_TEXT(h.rowText(2), "B");
    }

    void floodOfLineFeedsKeepsTheLastLinesInOrder() {
        TerminalHarness h(8, 5, 1000);
        std::string data;
        for (int i = 0; i < 2000; ++i) {
            data += std::to_string(i) + "\r\n";
        }
        h.feed(data);
        COMPARE_TEXT(h.rowText(0), "1996");
        COMPARE_TEXT(h.rowText(3), "1999");
        COMPARE_TEXT(h.rowText(4), "");
        QCOMPARE(h.term().scrollbackSize(), std::size_t{1000});
    }

    void scrollRegionConfinesScrolling() {
        auto h = make(5, 5);
        h.feedScript(R"(a\r\nb\r\nc\r\nd\r\ne)");
        h.feedScript(R"(\e[2;4r)");  // region rows 2..4
        QCOMPARE(h.term().cursor().row, 0);  // DECSTBM homes the cursor
        h.feedScript(R"(\e[4;1H\n)");        // LF at region bottom
        COMPARE_TEXT(h.rowText(0), "a");
        COMPARE_TEXT(h.rowText(1), "c");
        COMPARE_TEXT(h.rowText(2), "d");
        COMPARE_TEXT(h.rowText(3), "");
        COMPARE_TEXT(h.rowText(4), "e");
        QCOMPARE(h.term().scrollbackSize(), std::size_t{0});  // not a full-screen scroll
    }

    void invalidScrollRegionIsIgnored() {
        auto h = make(5, 5);
        h.feedScript(R"(\e[4;2r)");
        QCOMPARE(h.term().screen().scrollTop(), 0);
        QCOMPARE(h.term().screen().scrollBottom(), 4);
        h.feedScript(R"(\e[2;99r)");
        QCOMPARE(h.term().screen().scrollBottom(), 4);
        h.feedScript(R"(\e[2;3r\e[r)");
        QCOMPARE(h.term().screen().scrollTop(), 0);
    }

    void originModeIsRelativeToRegion() {
        auto h = make(5, 6);
        h.feedScript(R"(\e[3;5r\e[?6h\e[1;1HX)");
        QCOMPARE(h.cell(2, 0).cp, U'X');
        h.feedScript(R"(\e[99;1HY)");
        QCOMPARE(h.cell(4, 0).cp, U'Y');
        h.feedScript(R"(\e[6n)");
        COMPARE_TEXT(h.response(), "\x1b[3;2R");
        h.feedScript(R"(\e[?6l)");
        QCOMPARE(h.term().cursor().row, 0);
    }

    void scrollUpAndDown() {
        auto h = make(5, 4);
        h.feedScript(R"(a\r\nb\r\nc\r\nd\e[2S)");
        COMPARE_TEXT(h.screenText(), "c\nd\n\n");
        h.feedScript(R"(\e[1T)");
        COMPARE_TEXT(h.screenText(), "\nc\nd\n");
    }

    // ------------------------------------------------------------- erasing
    void eraseInLine() {
        auto h = make();
        h.feedScript(R"(0123456789\e[1;5H\e[K)");
        COMPARE_TEXT(h.rowText(0), "0123");
        h.feedScript(R"(\e[1;1H0123456789\e[1;5H\e[1K)");
        COMPARE_TEXT(h.rowText(0), "     56789");
        h.feedScript(R"(\e[2K)");
        COMPARE_TEXT(h.rowText(0), "");
    }

    void eraseInDisplay() {
        auto h = make(5, 3);
        h.feedScript(R"(11111\r\n22222\r\n33333\e[2;3H\e[J)");
        COMPARE_TEXT(h.screenText(), "11111\n22\n");
        h.feedScript(R"(\e[H\e[2J)");
        COMPARE_TEXT(h.screenText(), "\n\n");
        h.feedScript(R"(11111\r\n22222\r\n33333\e[2;3H\e[1J)");
        COMPARE_TEXT(h.screenText(), "\n   22\n33333");
    }

    void clearScreenAndHome() {
        auto h = make(5, 3);
        h.feedScript(R"(junk\e[2J\e[HHi)");
        COMPARE_TEXT(h.screenText(), "Hi\n\n");
    }

    void eraseCharacters() {
        auto h = make();
        h.feedScript(R"(0123456789\e[1;3H\e[3X)");
        COMPARE_TEXT(h.rowText(0), "01   56789");
        QCOMPARE(h.term().cursor().col, 2);
    }

    void eraseUsesCurrentBackground() {
        auto h = make();
        h.feedScript(R"(\e[44m\e[K)");
        QCOMPARE(h.cell(0, 5).bg, idx(4));
        h.feedScript(R"(\e[0m\e[2;1H\e[K)");
        QCOMPARE(h.cell(1, 5).bg, kDefaultColor);
    }

    void eraseScrollbackWithMode3() {
        auto h = make(5, 2);
        h.feedScript(R"(a\r\nb\r\nc\r\nd)");
        QVERIFY(h.term().scrollbackSize() > 0);
        h.feedScript(R"(\e[3J)");
        QCOMPARE(h.term().scrollbackSize(), std::size_t{0});
    }

    // ------------------------------------------------------ insert / delete
    void insertAndDeleteCharacters() {
        auto h = make();
        h.feedScript(R"(0123456789\e[1;3H\e[2@)");
        COMPARE_TEXT(h.rowText(0), "01  234567");
        h.feedScript(R"(\e[3P)");
        COMPARE_TEXT(h.rowText(0), "0134567");
        QCOMPARE(h.term().cursor().col, 2);
    }

    void insertAndDeleteLines() {
        auto h = make(3, 4);
        h.feedScript(R"(a\r\nb\r\nc\r\nd\e[2;1H\e[L)");
        COMPARE_TEXT(h.screenText(), "a\n\nb\nc");
        h.feedScript(R"(\e[2M)");
        COMPARE_TEXT(h.screenText(), "a\nc\n\n");
    }

    void insertDeleteLinesRespectScrollRegion() {
        auto h = make(3, 5);
        h.feedScript(R"(a\r\nb\r\nc\r\nd\r\ne)");
        h.feedScript(R"(\e[2;4r\e[2;1H\e[L)");
        COMPARE_TEXT(h.screenText(), "a\n\nb\nc\ne");
        h.feedScript(R"(\e[5;1H\e[L)");  // outside the region: ignored
        COMPARE_TEXT(h.screenText(), "a\n\nb\nc\ne");
    }

    void insertMode() {
        auto h = make();
        h.feedScript(R"(abc\e[1;2H\e[4hXY)");
        COMPARE_TEXT(h.rowText(0), "aXYbc");
        h.feedScript(R"(\e[4l\e[1;1HZ)");
        COMPARE_TEXT(h.rowText(0), "ZXYbc");
    }

    void repeatPreviousCharacter() {
        auto h = make();
        h.feedScript(R"(A\e[3b)");
        COMPARE_TEXT(h.rowText(0), "AAAA");
    }

    // -------------------------------------------------------------- colors
    void ansiForegroundAndBackground() {
        auto h = make();
        h.feedScript(R"(\e[31mR\e[42mG\e[0mN)");
        QCOMPARE(h.cell(0, 0).fg, idx(1));
        QCOMPARE(h.cell(0, 1).fg, idx(1));
        QCOMPARE(h.cell(0, 1).bg, idx(2));
        QCOMPARE(h.cell(0, 2).fg, kDefaultColor);
        QCOMPARE(h.cell(0, 2).bg, kDefaultColor);
    }

    void brightColors() {
        auto h = make();
        h.feedScript(R"(\e[91;102mX)");
        QCOMPARE(h.cell(0, 0).fg, idx(9));
        QCOMPARE(h.cell(0, 0).bg, idx(10));
    }

    void indexed256Colors() {
        auto h = make();
        h.feedScript(R"(\e[38;5;123;48;5;200mX)");
        QCOMPARE(h.cell(0, 0).fg, idx(123));
        QCOMPARE(h.cell(0, 0).bg, idx(200));
    }

    void trueColor() {
        auto h = make();
        h.feedScript(R"(\e[38;2;255;128;0;48;2;1;2;3mX)");
        QCOMPARE(h.cell(0, 0).fg, rgbColor(255, 128, 0));
        QCOMPARE(h.cell(0, 0).bg, rgbColor(1, 2, 3));
        QVERIFY(colorKind(h.cell(0, 0).fg) == ColorKind::Rgb);
    }

    void trueColorColonForms() {
        auto h = make();
        h.feedScript(R"(\e[38:2::10:20:30mA\e[48:2:40:50:60mB\e[38:5:99mC)");
        QCOMPARE(h.cell(0, 0).fg, rgbColor(10, 20, 30));
        QCOMPARE(h.cell(0, 1).bg, rgbColor(40, 50, 60));
        QCOMPARE(h.cell(0, 2).fg, idx(99));
    }

    void malformedExtendedColorsDoNotCrash() {
        auto h = make();
        h.feedScript(R"(\e[38;5mX\e[38;2;1;2mY\e[38mZ\e[48;9;9mW)");
        QCOMPARE(h.cell(0, 0).fg, kDefaultColor);
        h.feedScript(R"(\e[38;5;999mQ)");
        QCOMPARE(h.cell(0, 4).fg, idx(255));
        VERIFY_INVARIANTS(h.term());
    }

    void defaultColorResets() {
        auto h = make();
        h.feedScript(R"(\e[31;42m\e[39mA\e[49mB)");
        QCOMPARE(h.cell(0, 0).fg, kDefaultColor);
        QCOMPARE(h.cell(0, 0).bg, idx(2));
        QCOMPARE(h.cell(0, 1).bg, kDefaultColor);
    }

    void textAttributes() {
        auto h = make();
        h.feedScript(R"(\e[1mB\e[2mD\e[3mI\e[4mU\e[5mK\e[7mV\e[8mH\e[9mS)");
        const auto a = h.cell(0, 7).attrs;
        QVERIFY(a & attr::Bold);
        QVERIFY(a & attr::Dim);
        QVERIFY(a & attr::Italic);
        QVERIFY(a & attr::Underline);
        QVERIFY(a & attr::Blink);
        QVERIFY(a & attr::Inverse);
        QVERIFY(a & attr::Hidden);
        QVERIFY(a & attr::Strike);
        QCOMPARE(static_cast<int>(h.cell(0, 0).attrs), static_cast<int>(attr::Bold));
    }

    void attributeResets() {
        auto h = make();
        h.feedScript(R"(\e[1;2;3;4;5;7;8;9m\e[22;23;24;25;27;28;29mX)");
        QCOMPARE(static_cast<int>(h.cell(0, 0).attrs), 0);
        h.feedScript(R"(\e[1;4mA\e[mB)");
        QVERIFY(h.cell(0, 1).attrs != 0);
        QCOMPARE(static_cast<int>(h.cell(0, 2).attrs), 0);
        h.feedScript(R"(\e[4:0mC\e[4:3mD)");
        QVERIFY(!(h.cell(0, 3).attrs & attr::Underline));
        QVERIFY(h.cell(0, 4).attrs & attr::Underline);
    }

    void sgrAppliesToCellsNotWholeRow() {
        auto h = make();
        h.feedScript(R"(ab\e[31mcd\e[0mef)");
        QCOMPARE(h.cell(0, 1).fg, kDefaultColor);
        QCOMPARE(h.cell(0, 2).fg, idx(1));
        QCOMPARE(h.cell(0, 4).fg, kDefaultColor);
    }

    // --------------------------------------------------------------- modes
    void modeStateAndQueries() {
        auto h = make();
        h.feedScript(R"(\e[?1h\e[?2004h\e[?1000h\e[?1006h\e=)");
        QVERIFY(h.term().mode(Mode::AppCursorKeys));
        QVERIFY(h.term().mode(Mode::BracketedPaste));
        QVERIFY(h.term().mode(Mode::AppKeypad));
        const auto im = h.term().inputModes();
        QVERIFY(im.appCursorKeys && im.bracketedPaste && im.appKeypad && im.mouseSgr);
        QVERIFY(im.mouse == MouseTracking::Normal);
        h.feedScript(R"(\e[?1003h)");
        QVERIFY(h.term().inputModes().mouse == MouseTracking::Any);
        h.feedScript(R"(\e[?1003l\e[?1000l\e>\e[?1l\e[?2004l)");
        QVERIFY(h.term().inputModes().mouse == MouseTracking::None);
        QVERIFY(!h.term().mode(Mode::AppKeypad));
        QVERIFY(!h.term().mode(Mode::AppCursorKeys));
    }

    void decrqmReportsModeState() {
        auto h = make();
        h.feedScript(R"(\e[?25$p)");
        COMPARE_TEXT(h.response(), "\x1b[?25;1$y");
        h.clearResponse();
        h.feedScript(R"(\e[?2004$p\e[?9999$p)");
        COMPARE_TEXT(h.response(), "\x1b[?2004;2$y\x1b[?9999;0$y");
    }

    void unknownModesAreIgnored() {
        auto h = make();
        h.feedScript(R"(\e[?9999h\e[9998l)");
        VERIFY_INVARIANTS(h.term());
    }

    // ------------------------------------------------------------ responses
    void deviceStatusReports() {
        auto h = make();
        h.feedScript(R"(\e[5n)");
        COMPARE_TEXT(h.response(), "\x1b[0n");
        h.clearResponse();
        h.feedScript(R"(\e[3;4H\e[6n)");
        COMPARE_TEXT(h.response(), "\x1b[3;4R");
    }

    void deviceAttributes() {
        auto h = make();
        h.feedScript(R"(\e[c)");
        QVERIFY(h.response().starts_with("\x1b[?62"));
        h.clearResponse();
        h.feedScript(R"(\e[>c)");
        QVERIFY(h.response().starts_with("\x1b[>"));
    }

    // --------------------------------------------------------- misc controls
    void bellAndTitleCallbacks() {
        auto h = make();
        int bells = 0;
        std::string title;
        h.term().callbacks.bell = [&] { ++bells; };
        h.term().callbacks.titleChanged = [&](std::string_view t) { title = std::string(t); };
        h.feedScript(R"(\a\a\e]0;my title\a)");
        QCOMPARE(bells, 2);
        COMPARE_TEXT(title, "my title");
        COMPARE_TEXT(h.term().title(), "my title");
        h.feedScript(R"(\e]2;with\x01control\x7f\e\\)");
        COMPARE_TEXT(h.term().title(), "withcontrol");
    }

    void ignoredOscCommandsDoNotAffectState() {
        auto h = make();
        h.feedScript(R"(\e]52;c;SGVsbG8=\a\e]8;;http://x\a\e]7;file:///tmp\aOK)");
        COMPARE_TEXT(h.rowText(0), "OK");
        COMPARE_TEXT(h.term().title(), "");
    }

    void hardResetRestoresDefaults() {
        auto h = make();
        h.feedScript(R"(\e[31m\e[?25l\e[?7lXYZ\e[2;4r\ec)");
        QVERIFY(h.term().mode(Mode::AutoWrap));
        QVERIFY(h.term().cursor().visible);
        QCOMPARE(h.term().screen().scrollTop(), 0);
        COMPARE_TEXT(h.screenText(), "\n\n\n\n");
        QCOMPARE(h.term().pen().fg, kDefaultColor);
    }

    void softResetRestoresModes() {
        auto h = make();
        h.feedScript(R"(\e[?6h\e[4h\e[31m\e[!p)");
        QVERIFY(!h.term().mode(Mode::Origin));
        QVERIFY(!h.term().mode(Mode::Insert));
        QCOMPARE(h.term().pen().fg, kDefaultColor);
    }

    void decSpecialGraphics() {
        auto h = make();
        h.feedScript(R"(\e(0lqk\e(Bab)");
        COMPARE_TEXT(h.rowText(0), "┌─┐ab");
        h.feedScript(R"(\r\e)0\x0eqx\x0fq)");
        COMPARE_TEXT(h.rowText(0), "─│qab");
    }

    void screenAlignmentTest() {
        auto h = make(4, 2);
        h.feedScript(R"(\e#8)");
        COMPARE_TEXT(h.screenText(), "EEEE\nEEEE");
    }

    void unknownSequencesAreHarmless() {
        auto h = make();
        h.feedScript(R"(\e[?7777z\e[1;2;3;4;5y\e[22;0;0t\eZ\e[=c\e[<m\eNx)");
        VERIFY_INVARIANTS(h.term());
    }

    void damageTrackingMarksOnlyChangedRows() {
        auto h = make(10, 5);
        h.term().clearDamage();
        QVERIFY(!h.term().anyDirty());
        h.feedScript(R"(\e[3;1Hhi)");
        QVERIFY(h.term().anyDirty());
        QVERIFY(h.term().rowDirty(2));
        QVERIFY(!h.term().rowDirty(0));
        QVERIFY(!h.term().rowDirty(4));
        h.term().clearDamage();
        h.feedScript(R"(\e[?7777h)");
        QVERIFY(!h.term().anyDirty());
    }

    void tinyScreensWork() {
        for (const auto& [cols, rows] : {std::pair{1, 1}, std::pair{1, 5}, std::pair{5, 1}, std::pair{2, 2}}) {
            TerminalHarness h(cols, rows, 10);
            h.feedScript(R"(hello\r\nworld\e[3;3H\e[2J\e[L\e[M\e[2@\e[2Pxx中\e[S\e[T\e7\e8)");
            VERIFY_INVARIANTS(h.term());
        }
    }
};

QTEST_APPLESS_MAIN(TestTerminal)
#include "test_terminal.moc"
