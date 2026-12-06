#include "TestSupport.h"

using namespace tt;

class TestSelection : public QObject {
    Q_OBJECT

    static std::int64_t top(const TerminalHarness& h) { return h.term().screenTopLine(); }

private slots:
    void characterSelectionWithinALine() {
        TerminalHarness h(20, 5);
        h.feed("hello world");
        Selection s;
        s.begin({top(h), 0}, SelectionMode::Character, h.term());
        s.extend({top(h), 4}, h.term());
        COMPARE_TEXT(s.text(h.term()), "hello");
    }

    void selectionAcrossLinesKeepsLineBreaks() {
        TerminalHarness h(20, 5);
        h.feedScript(R"(abc\r\ndef\r\nghi)");
        Selection s;
        s.begin({top(h), 1}, SelectionMode::Character, h.term());
        s.extend({top(h) + 2, 1}, h.term());
        COMPARE_TEXT(s.text(h.term()), "bc\ndef\ngh");
    }

    void selectingBackwardsIsNormalized() {
        TerminalHarness h(20, 5);
        h.feedScript(R"(abc\r\ndef)");
        Selection s;
        s.begin({top(h) + 1, 1}, SelectionMode::Character, h.term());
        s.extend({top(h), 1}, h.term());
        COMPARE_TEXT(s.text(h.term()), "bc\nde");
        QVERIFY(s.start() < s.end());
    }

    void trailingBlanksAreNotCopied() {
        TerminalHarness h(20, 5);
        h.feedScript(R"(ab\r\ncd)");
        Selection s;
        s.begin({top(h), 0}, SelectionMode::Character, h.term());
        s.extend({top(h) + 1, 19}, h.term());
        COMPARE_TEXT(s.text(h.term()), "ab\ncd");
    }

    void interiorBlanksAreKept() {
        TerminalHarness h(20, 5);
        h.feed("a   b");
        Selection s;
        s.begin({top(h), 0}, SelectionMode::Character, h.term());
        s.extend({top(h), 19}, h.term());
        COMPARE_TEXT(s.text(h.term()), "a   b");
    }

    void softWrappedRowsAreJoinedWithoutNewline() {
        TerminalHarness h(5, 4);
        h.feedScript(R"(abcdefghij\r\nxyz)");
        Selection s;
        s.begin({top(h), 0}, SelectionMode::Character, h.term());
        s.extend({top(h) + 2, 2}, h.term());
        COMPARE_TEXT(s.text(h.term()), "abcdefghij\nxyz");
    }

    void wideCharactersAreCopiedOnce() {
        TerminalHarness h(10, 3);
        h.feed("中文x");
        Selection s;
        s.begin({top(h), 0}, SelectionMode::Character, h.term());
        s.extend({top(h), 3}, h.term());
        COMPARE_TEXT(s.text(h.term()), "中文");
        Selection mid;  // starting on the second half still copies the whole character
        mid.begin({top(h), 1}, SelectionMode::Character, h.term());
        mid.extend({top(h), 3}, h.term());
        COMPARE_TEXT(mid.text(h.term()), "中文");
    }

    void combiningCharactersAreCopied() {
        TerminalHarness h(10, 3);
        h.feed("e\u0301a");
        Selection s;
        s.begin({top(h), 0}, SelectionMode::Character, h.term());
        s.extend({top(h), 1}, h.term());
        COMPARE_TEXT(s.text(h.term()), "e\u0301a");
    }

    void wordSelection() {
        TerminalHarness h(30, 3);
        h.feed("foo bar-baz qux");
        Selection s;
        s.begin({top(h), 5}, SelectionMode::Word, h.term());
        COMPARE_TEXT(s.text(h.term()), "bar-baz");
        s.extend({top(h), 13}, h.term());  // drag onto "qux": whole words stay selected
        COMPARE_TEXT(s.text(h.term()), "bar-baz qux");
        Selection sp;
        sp.begin({top(h), 3}, SelectionMode::Word, h.term());  // double click on a space
        COMPARE_TEXT(sp.text(h.term()), " ");
    }

    void lineSelectionCoversWholeLogicalLine() {
        TerminalHarness h(5, 4);
        h.feedScript(R"(abcdefgh\r\nxy)");
        Selection s;
        s.begin({top(h) + 1, 2}, SelectionMode::Line, h.term());  // second row of the wrapped line
        COMPARE_TEXT(s.text(h.term()), "abcdefgh");
        Selection t;
        t.begin({top(h) + 2, 0}, SelectionMode::Line, h.term());
        COMPARE_TEXT(t.text(h.term()), "xy");
    }

    void rectangularSelection() {
        TerminalHarness h(10, 4);
        h.feedScript(R"(abcdef\r\nghijkl\r\nmnopqr)");
        Selection s;
        s.begin({top(h), 1}, SelectionMode::Rectangular, h.term());
        s.extend({top(h) + 2, 3}, h.term());
        COMPARE_TEXT(s.text(h.term()), "bcd\nhij\nnop");
        QVERIFY(s.contains(top(h) + 1, 2, 10));
        QVERIFY(!s.contains(top(h) + 1, 4, 10));
        // dragging to the left of the anchor still yields a proper rectangle
        s.extend({top(h) + 2, 0}, h.term());
        COMPARE_TEXT(s.text(h.term()), "ab\ngh\nmn");
    }

    void selectionFollowsTextWhenOutputScrolls() {
        TerminalHarness h(10, 3, 100);
        h.feedScript(R"(keep\r\nb\r\nc)");
        Selection s;
        s.begin({top(h), 0}, SelectionMode::Character, h.term());
        s.extend({top(h), 3}, h.term());
        h.feedScript(R"(\r\nd\r\ne\r\nf)");  // "keep" scrolls into history
        QVERIFY(h.term().scrollbackSize() > 0);
        COMPARE_TEXT(s.text(h.term()), "keep");
    }

    void selectionSurvivesHistoryEviction() {
        TerminalHarness h(10, 2, 3);
        h.feed("mark\r\n");
        Selection s;
        s.begin({h.term().firstLine(), 0}, SelectionMode::Character, h.term());
        s.extend({h.term().firstLine(), 3}, h.term());
        for (int i = 0; i < 20; ++i) {
            h.feed("x\r\n");  // "mark" is evicted from history
        }
        COMPARE_TEXT(s.text(h.term()), "");  // gone, and no crash
    }

    void selectAllIncludesHistory() {
        TerminalHarness h(10, 2, 100);
        h.feedScript(R"(a\r\nb\r\nc\r\nd)");
        Selection s;
        s.selectAll(h.term());
        COMPARE_TEXT(s.text(h.term()), "a\nb\nc\nd");
    }

    void clearAndRevision() {
        TerminalHarness h(10, 2);
        Selection s;
        QVERIFY(!s.active());
        s.begin({top(h), 0}, SelectionMode::Character, h.term());
        QVERIFY(s.active());
        const auto rev = s.revision();
        s.extend({top(h), 2}, h.term());
        QVERIFY(s.revision() > rev);
        s.clear();
        QVERIFY(!s.active());
        COMPARE_TEXT(s.text(h.term()), "");
        QVERIFY(!s.contains(top(h), 0, 10));
        s.extend({top(h), 2}, h.term());  // extending an inactive selection is ignored
        QVERIFY(!s.active());
    }

    void columnsOnReportsPerLineSpans() {
        TerminalHarness h(10, 4);
        Selection s;
        s.begin({top(h), 4}, SelectionMode::Character, h.term());
        s.extend({top(h) + 2, 2}, h.term());
        QCOMPARE(*s.columnsOn(top(h), 10), std::make_pair(4, 9));
        QCOMPARE(*s.columnsOn(top(h) + 1, 10), std::make_pair(0, 9));
        QCOMPARE(*s.columnsOn(top(h) + 2, 10), std::make_pair(0, 2));
        QVERIFY(!s.columnsOn(top(h) + 3, 10).has_value());
    }

    void alternateScreenSelection() {
        TerminalHarness h(10, 3, 100);
        h.feedScript(R"(primary\e[?1049h\e[Halt text)");
        Selection s;
        s.begin({h.term().screenTopLine(), 0}, SelectionMode::Character, h.term());
        s.extend({h.term().screenTopLine(), 7}, h.term());
        COMPARE_TEXT(s.text(h.term()), "alt text");
    }

    void customNewline() {
        TerminalHarness h(10, 3);
        h.feedScript(R"(a\r\nb)");
        Selection s;
        s.begin({top(h), 0}, SelectionMode::Character, h.term());
        s.extend({top(h) + 1, 0}, h.term());
        SelectionTextOptions options;
        options.newline = "\r\n";
        COMPARE_TEXT(s.text(h.term(), options), "a\r\nb");
    }

    void outOfRangePointsAreHandled() {
        TerminalHarness h(10, 3);
        h.feed("abc");
        Selection s;
        s.begin({top(h) - 1000, -5}, SelectionMode::Word, h.term());
        s.extend({top(h) + 1000, 500}, h.term());
        (void)s.text(h.term());
        Selection l;
        l.begin({top(h) + 1000, 500}, SelectionMode::Line, h.term());
        (void)l.text(h.term());
    }
};

QTEST_APPLESS_MAIN(TestSelection)
#include "test_selection.moc"
