#include <random>

#include "TestSupport.h"

using namespace tt;

class TestResize : public QObject {
    Q_OBJECT
private slots:
    void standardSizesAreUsable_data() {
        QTest::addColumn<int>("cols");
        QTest::addColumn<int>("rows");
        QTest::newRow("1x1") << 1 << 1;
        QTest::newRow("10x10") << 10 << 10;
        QTest::newRow("80x24") << 80 << 24;
        QTest::newRow("120x40") << 120 << 40;
        QTest::newRow("200x60") << 200 << 60;
        QTest::newRow("500x100") << 500 << 100;
    }
    void standardSizesAreUsable() {
        QFETCH(int, cols);
        QFETCH(int, rows);
        TerminalHarness h(cols, rows, 1000);
        QCOMPARE(h.term().cols(), cols);
        QCOMPARE(h.term().rows(), rows);
        for (int i = 0; i < rows * 2; ++i) {
            h.feed("line " + std::to_string(i) + " 中文 \x1b[31mred\x1b[0m\r\n");
        }
        h.feed("\x1b[H\x1b[2J\x1b[999;999Hx");
        QCOMPARE(h.term().cursor().row, rows - 1);
        VERIFY_INVARIANTS(h.term());
    }

    void growingKeepsContent() {
        TerminalHarness h(10, 3, 100);
        h.feedScript(R"(abc\r\ndef\r\nghi)");
        h.term().resize(20, 6);
        QCOMPARE(h.term().cols(), 20);
        QCOMPARE(h.term().rows(), 6);
        COMPARE_TEXT(h.rowText(0), "abc");
        COMPARE_TEXT(h.rowText(2), "ghi");
        QCOMPARE(h.term().cursor().row, 2);
        QCOMPARE(h.term().cursor().col, 3);
        VERIFY_INVARIANTS(h.term());
    }

    void shrinkingHeightPushesTopRowsToHistoryKeepingCursorVisible() {
        TerminalHarness h(10, 5, 100);
        h.feedScript(R"(1\r\n2\r\n3\r\n4\r\n5)");
        h.term().resize(10, 3);
        COMPARE_TEXT(h.screenText(), "3\n4\n5");
        QCOMPARE(h.term().scrollbackSize(), std::size_t{2});
        QCOMPARE(h.term().cursor().row, 2);
        COMPARE_TEXT(h.lineText(h.term().firstLine()), "1");
    }

    void shrinkingHeightPrefersDroppingBlankRowsBelowCursor() {
        TerminalHarness h(10, 6, 100);
        h.feedScript(R"(a\r\nb)");
        h.term().resize(10, 3);
        COMPARE_TEXT(h.screenText(), "a\nb\n");
        QCOMPARE(h.term().scrollbackSize(), std::size_t{0});
        QCOMPARE(h.term().cursor().row, 1);
    }

    void growingHeightPullsHistoryBack() {
        TerminalHarness h(10, 3, 100);
        h.feedScript(R"(1\r\n2\r\n3\r\n4\r\n5)");
        QCOMPARE(h.term().scrollbackSize(), std::size_t{2});
        h.term().resize(10, 5);
        COMPARE_TEXT(h.screenText(), "1\n2\n3\n4\n5");
        QCOMPARE(h.term().scrollbackSize(), std::size_t{0});
        QCOMPARE(h.term().cursor().row, 4);
    }

    void shrinkingWidthRewrapsAndTracksCursor() {
        TerminalHarness h(10, 4, 100);
        h.feed("abcdefghij");  // exactly one row; cursor pending at col 9
        h.term().resize(5, 4);
        COMPARE_TEXT(h.rowText(0), "abcde");
        COMPARE_TEXT(h.rowText(1), "fghij");
        QVERIFY(h.term().screen().row(0).wrapped);
        h.feed("K");  // cursor must continue after 'j'
        COMPARE_TEXT(h.rowText(2), "K");
        VERIFY_INVARIANTS(h.term());
    }

    void growingWidthJoinsWrappedRows() {
        TerminalHarness h(5, 4, 100);
        h.feed("abcdefghijkl");  // wraps over three rows
        h.term().resize(20, 4);
        COMPARE_TEXT(h.rowText(0), "abcdefghijkl");
        COMPARE_TEXT(h.rowText(1), "");
        QCOMPARE(h.term().cursor().row, 0);
        QCOMPARE(h.term().cursor().col, 12);
        h.feed("!");
        COMPARE_TEXT(h.rowText(0), "abcdefghijkl!");
    }

    void hardLineBreaksAreNotJoined() {
        TerminalHarness h(5, 4, 100);
        h.feedScript(R"(abc\r\ndef)");
        h.term().resize(20, 4);
        COMPARE_TEXT(h.rowText(0), "abc");
        COMPARE_TEXT(h.rowText(1), "def");
    }

    void roundTripResizeRestoresText() {
        TerminalHarness h(20, 10, 100);
        h.feedScript(R"(the quick brown fox\r\njumps over\r\nthe lazy dog)");
        const std::string before = h.screenText();
        h.term().resize(7, 10);
        h.term().resize(20, 10);
        COMPARE_TEXT(h.screenText(), before.c_str());
        VERIFY_INVARIANTS(h.term());
    }

    void wideCharactersSurviveReflow() {
        TerminalHarness h(10, 4, 100);
        h.feed("中文字符测试ab");
        const std::string before = h.screenText();
        COMPARE_TEXT(h.rowText(0), "中文字符测");
        COMPARE_TEXT(h.rowText(1), "试ab");
        h.term().resize(5, 4);  // two wide characters per row, with a spacer in column 4
        VERIFY_INVARIANTS(h.term());
        COMPARE_TEXT(h.rowText(0), "中文");
        h.term().resize(10, 4);
        VERIFY_INVARIANTS(h.term());
        COMPARE_TEXT(h.screenText(), before.c_str());
        h.term().resize(20, 4);
        COMPARE_TEXT(h.rowText(0), "中文字符测试ab");
    }

    void combiningMarksSurviveReflow() {
        TerminalHarness h(6, 3, 100);
        h.feed("e\u0301e\u0301e\u0301e\u0301e\u0301e\u0301e\u0301");
        h.term().resize(3, 4);
        h.term().resize(10, 3);
        COMPARE_TEXT(h.rowText(0), "e\u0301e\u0301e\u0301e\u0301e\u0301e\u0301e\u0301");
    }

    void widthOneAndHeightOneNeverCrash() {
        TerminalHarness h(10, 5, 100);
        h.feed("hello 中文\r\nworld\r\n\x1b[31mcolor\x1b[0m");
        h.term().resize(1, 1);
        VERIFY_INVARIANTS(h.term());
        h.feed("abc 中 \r\n\r\n");
        VERIFY_INVARIANTS(h.term());
        h.term().resize(80, 24);
        VERIFY_INVARIANTS(h.term());
        h.feed("ok");
        VERIFY_INVARIANTS(h.term());
    }

    void sameSizeIsNoOp() {
        TerminalHarness h(10, 5, 100);
        h.feed("abc");
        h.term().clearDamage();
        h.term().resize(10, 5);
        QVERIFY(!h.term().anyDirty());
    }

    void sizesAreClamped() {
        TerminalHarness h(10, 5, 100);
        h.term().resize(0, 0);
        QCOMPARE(h.term().cols(), 1);
        QCOMPARE(h.term().rows(), 1);
        h.term().resize(1000000, 1000000);
        QCOMPARE(h.term().cols(), Terminal::kMaxColumns);
        QCOMPARE(h.term().rows(), Terminal::kMaxRows);
        VERIFY_INVARIANTS(h.term());
    }

    void resizeWhileAlternateScreenIsActive() {
        TerminalHarness h(20, 5, 100);
        h.feedScript(R"(primary text\e[?1049h\e[Halt)");
        h.term().resize(10, 8);
        VERIFY_INVARIANTS(h.term());
        COMPARE_TEXT(h.rowText(0), "alt");
        h.feedScript(R"(\e[?1049l)");
        VERIFY_INVARIANTS(h.term());
        COMPARE_TEXT(h.rowText(0), "primary te");
        COMPARE_TEXT(h.rowText(1), "xt");
    }

    void scrollRegionIsResetByResize() {
        TerminalHarness h(10, 10, 100);
        h.feedScript(R"(\e[3;6r)");
        h.term().resize(10, 8);
        QCOMPARE(h.term().screen().scrollTop(), 0);
        QCOMPARE(h.term().screen().scrollBottom(), 7);
    }

    void tabStopsFollowWidth() {
        TerminalHarness h(10, 3, 100);
        h.term().resize(40, 3);
        h.feedScript(R"(\r\t\t\tX)");
        QCOMPARE(h.term().cursor().col, 25);
    }

    void randomResizeSequencesKeepInvariants() {
        std::mt19937 rng(2024);
        TerminalHarness h(40, 12, 200);
        const char* samples[] = {"plain text that is somewhat long and wraps around\r\n",
                                 "中文测试 wide chars mixed in line\r\n",
                                 "\x1b[31mred\x1b[0m e\u0301 accents\r\n",
                                 "\x1b[2;5r\x1b[?6h\x1b[3;3Hx\x1b[?6l\x1b[r",
                                 "\x1b[?1049hALT\x1b[?1049l"};
        for (int i = 0; i < 400; ++i) {
            if (rng() % 3 == 0) {
                h.term().resize(static_cast<int>(1 + rng() % 90), static_cast<int>(1 + rng() % 40));
            } else {
                h.feed(samples[rng() % 5]);
            }
            const QString why = checkInvariants(h.term());
            QVERIFY2(why.isEmpty(), qPrintable(QString("iteration %1: %2").arg(i).arg(why)));
        }
    }
};

QTEST_APPLESS_MAIN(TestResize)
#include "test_resize.moc"
