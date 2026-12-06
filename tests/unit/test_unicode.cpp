#include "TestSupport.h"

using namespace tt;

class TestUnicode : public QObject {
    Q_OBJECT

    static TerminalHarness make(int cols = 10, int rows = 4) { return TerminalHarness(cols, rows, 100); }

private slots:
    void characterWidths() {
        QCOMPARE(charWidth(U'a'), 1);
        QCOMPARE(charWidth(U'é'), 1);
        QCOMPARE(charWidth(0x0627), 1);   // Arabic alef
        QCOMPARE(charWidth(0x4E2D), 2);   // CJK
        QCOMPARE(charWidth(0x3042), 2);   // Hiragana
        QCOMPARE(charWidth(0xD55C), 2);   // Hangul syllable
        QCOMPARE(charWidth(0xFF21), 2);   // fullwidth A
        QCOMPARE(charWidth(0x1F600), 2);  // emoji
        QCOMPARE(charWidth(0x0301), 0);   // combining acute
        QCOMPARE(charWidth(0x064E), 0);   // Arabic fatha
        QCOMPARE(charWidth(0x200D), 0);   // ZWJ
        QCOMPARE(charWidth(0xFE0F), 0);   // variation selector
        QCOMPARE(charWidth(0x07), 0);     // control
        QCOMPARE(charWidth(0x1F3FB), 0);  // skin tone modifier joins the previous emoji
    }

    void asciiAndLatin() {
        auto h = make(20);
        h.feed("café naïve Ünï");
        COMPARE_TEXT(h.rowText(0), "café naïve Ünï");
        QCOMPARE(h.term().cursor().col, 14);
    }

    void arabic() {
        auto h = make(20);
        h.feed("مرحبا بالعالم");
        COMPARE_TEXT(h.rowText(0), "مرحبا بالعالم");
        QCOMPARE(h.term().cursor().col, 13);
        VERIFY_INVARIANTS(h.term());
    }

    void arabicWithDiacriticsKeepsCellCount() {
        auto h = make(20);
        h.feed("سَلام");  // sin + fatha + lam + alef + meem
        QCOMPARE(h.term().cursor().col, 4);
        COMPARE_TEXT(h.rowText(0), "سَلام");
    }

    void cjkOccupiesTwoCells() {
        auto h = make(10);
        h.feed("中文");
        QVERIFY(h.cell(0, 0).isWide());
        QVERIFY(h.cell(0, 1).isContinuation());
        QVERIFY(h.cell(0, 2).isWide());
        QCOMPARE(h.cell(0, 0).cp, char32_t{0x4E2D});
        QCOMPARE(h.term().cursor().col, 4);
        COMPARE_TEXT(h.rowText(0), "中文");
    }

    void japaneseAndKorean() {
        auto h = make(20);
        h.feed("日本語 한국어 ｱｲ");
        COMPARE_TEXT(h.rowText(0), "日本語 한국어 ｱｲ");
        QCOMPARE(h.term().cursor().col, 6 + 1 + 6 + 1 + 2);  // halfwidth katakana are narrow
        VERIFY_INVARIANTS(h.term());
    }

    void emojiIsWide() {
        auto h = make(10);
        h.feed("a😀b");
        QVERIFY(h.cell(0, 1).isWide());
        QCOMPARE(h.cell(0, 3).cp, U'b');
        COMPARE_TEXT(h.rowText(0), "a😀b");
    }

    void combiningMarkJoinsPreviousCell() {
        auto h = make();
        h.feed("e\u0301x");
        QCOMPARE(h.term().cursor().col, 2);
        QVERIFY(h.cell(0, 0).hasCluster());
        COMPARE_TEXT(h.rowText(0), "e\u0301x");
        h.feed("\r\n");
        h.feed("a\u0308\u0323");  // two marks on one base
        QCOMPARE(h.term().cursor().col, 1);
        COMPARE_TEXT(h.rowText(1), "a\u0308\u0323");
    }

    void combiningMarkAfterWideCharAttachesToBase() {
        auto h = make();
        h.feed("中\u0301");
        QCOMPARE(h.term().cursor().col, 2);
        QVERIFY(h.cell(0, 0).hasCluster());
        VERIFY_INVARIANTS(h.term());
    }

    void combiningMarkAtLineStartIsDropped() {
        auto h = make();
        h.feed("\u0301");
        QCOMPARE(h.term().cursor().col, 0);
        VERIFY_INVARIANTS(h.term());
    }

    void combiningMarkAfterPendingWrap() {
        auto h = make(4);
        h.feed("abcd\u0301");  // cursor is parked after 'd' with a pending wrap
        QVERIFY(h.cell(0, 3).hasCluster());
        QCOMPARE(h.term().cursor().row, 0);
    }

    void wideCharWrapsInsteadOfSplitting() {
        auto h = make(10);
        h.feed("123456789中");
        COMPARE_TEXT(h.rowText(0), "123456789");
        COMPARE_TEXT(h.rowText(1), "中");
        QVERIFY(h.term().screen().row(0).wrapped);
        QVERIFY(h.cell(0, 9).attrs & attr::Spacer);
        VERIFY_INVARIANTS(h.term());
    }

    void overwritingHalfOfWideCharBlanksTheOtherHalf() {
        auto h = make();
        h.feed("中文");
        h.feedScript(R"(\e[1Ga)");  // overwrite the first half
        QCOMPARE(h.cell(0, 0).cp, U'a');
        QVERIFY(!h.cell(0, 1).isContinuation());
        h.feedScript(R"(\e[3Gb)");  // overwrite the second half of 文? col 2 is its first half
        VERIFY_INVARIANTS(h.term());
        h.feedScript(R"(\e[1;4Hc)");  // col 3 is the continuation of the second wide char
        VERIFY_INVARIANTS(h.term());
    }

    void erasingHalfOfWideCharBlanksTheOtherHalf() {
        auto h = make();
        h.feed("中文");
        h.feedScript(R"(\e[1;2H\e[K)");  // erase from the continuation cell
        VERIFY_INVARIANTS(h.term());
        COMPARE_TEXT(h.rowText(0), "");
        auto g = make();
        g.feed("中文");
        g.feedScript(R"(\e[1;3H\e[1K)");  // erase up to the first half of the second char
        VERIFY_INVARIANTS(g.term());
    }

    void insertAndDeleteCharsKeepWideCharsIntact() {
        auto h = make(6);
        h.feed("中文語");
        h.feedScript(R"(\e[1;1H\e[@)");
        VERIFY_INVARIANTS(h.term());
        h.feedScript(R"(\e[1;1H\e[P)");
        VERIFY_INVARIANTS(h.term());
        h.feedScript(R"(\e[1;2H\e[2P)");
        VERIFY_INVARIANTS(h.term());
    }

    void invalidUtf8BecomesReplacementCharacter() {
        auto h = make();
        h.feed(std::string("a\xFF" "b", 3));
        COMPARE_TEXT(h.rowText(0), "a\uFFFDb");
        auto g = make();
        g.feed(std::string("\xC0\x80" "x", 3));  // overlong NUL
        COMPARE_TEXT(g.rowText(0), "\uFFFD\uFFFDx");
    }

    void strayContinuationByte() {
        auto h = make();
        h.feed(std::string("a\x80" "b", 3));
        COMPARE_TEXT(h.rowText(0), "a\uFFFDb");
    }

    void surrogatesAndOutOfRangeAreRejected() {
        auto h = make();
        h.feed(std::string("\xED\xA0\x80Z", 4));  // U+D800
        COMPARE_TEXT(h.rowText(0), "\uFFFDZ");
        auto g = make();
        g.feed(std::string("\xF4\x90\x80\x80Z", 5));  // U+110000
        COMPARE_TEXT(g.rowText(0), "\uFFFDZ");
        auto k = make();
        k.feed(std::string("\xF8\x88\x80\x80\x80Z", 6));
        VERIFY_INVARIANTS(k.term());
    }

    void truncatedSequenceFollowedByAscii() {
        auto h = make();
        h.feed(std::string("\xE4\xB8" "a", 3));
        COMPARE_TEXT(h.rowText(0), "\uFFFDa");
    }

    void truncatedSequenceFollowedByEscape() {
        auto h = make();
        h.feed(std::string("\xE4\xB8\x1B[31mX", 8));
        COMPARE_TEXT(h.rowText(0), "\uFFFDX");
        QCOMPARE(h.cell(0, 1).fg, idx(1));
    }

    void sequencesSplitAcrossReadsAtEveryBoundary() {
        const std::string text = "a中é😀b";
        for (std::size_t split = 1; split < text.size(); ++split) {
            auto h = make(20);
            h.feed(std::string_view(text).substr(0, split));
            h.feed(std::string_view(text).substr(split));
            COMPARE_TEXT(h.rowText(0), "a中é😀b");
            QCOMPARE(h.term().cursor().col, 1 + 2 + 1 + 2 + 1);
        }
    }

    void sequencesSplitIntoSingleBytes() {
        auto h = make(30);
        const std::string text = "ASCII é 中文 한국어 مرحبا 😀 e\u0301";
        h.feedChunked(text, 1);
        COMPARE_TEXT(h.rowText(0), "ASCII é 中文 한국어 مرحبا 😀 e\u0301");
    }

    void utf8InsideEscapeSequencesDoesNotCorruptState() {
        auto h = make();
        h.feed("\x1b[1é" "mX");  // non-ASCII byte inside CSI aborts the sequence
        VERIFY_INVARIANTS(h.term());
    }

    void titleKeepsUtf8() {
        auto h = make();
        h.feed("\x1b]0;日本語 title\a");
        COMPARE_TEXT(h.term().title(), "日本語 title");
    }

    void historyRoundTripPreservesWideAndCombining() {
        TerminalHarness h(10, 2, 100);
        h.feed("中文 e\u0301x\r\n中\u0301!\r\n.\r\n");
        QCOMPARE(h.term().scrollbackSize(), std::size_t{2});
        COMPARE_TEXT(h.lineText(h.term().firstLine()), "中文 e\u0301x");
        COMPARE_TEXT(h.lineText(h.term().firstLine() + 1), "中\u0301!");
    }
};

QTEST_APPLESS_MAIN(TestUnicode)
#include "test_unicode.moc"
