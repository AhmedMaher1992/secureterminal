#include <QtTest>
#include <QElapsedTimer>

#include "terminal/core/Terminal.h"
#include "ui/terminal/TerminalSearchProvider.h"

using namespace st::term;
using namespace st::ui;

class TerminalSearchTest : public QObject {
    Q_OBJECT
private:
    static TerminalSearchProvider find(const Terminal& term, const QString& query, LinePoint from,
                                       TerminalSearchProvider::Direction direction = TerminalSearchProvider::Direction::Forward,
                                       TerminalSearchOptions options = {}, bool wrap = true) {
        TerminalSearchProvider search;
        search.begin(term, query, options, from, direction, wrap);
        return search;
    }
    static bool run(TerminalSearchProvider& search) {
        while (!search.advance(2)) {}
        return search.found();
    }

private slots:
    void asciiAndAnsiStyledText() {
        Terminal term({20, 3, 100});
        term.feed("alpha \x1b[31mNeedle\x1b[0m omega\r\n");
        auto search = find(term, "needle", {term.firstLine(), -1});
        QVERIFY(run(search));
        QCOMPARE(search.match().start.line, term.firstLine());
        QCOMPARE(search.match().start.col, 6);
        QCOMPARE(search.match().end.col, 11);
    }

    void caseSensitivityWholeWordAndReverseWrap() {
        Terminal term({16, 2, 20});
        term.feed("cat scatter Cat\r\ncat\r\n");
        TerminalSearchOptions whole;
        whole.wholeWord = true;
        auto first = find(term, "cat", {term.firstLine(), -1}, TerminalSearchProvider::Direction::Forward, whole);
        QVERIFY(run(first));
        QCOMPARE(first.match().start.col, 0);

        auto next = find(term, "cat", first.match().start, TerminalSearchProvider::Direction::Forward, whole);
        QVERIFY(run(next));
        QCOMPARE(next.match().start.col, 12);

        TerminalSearchOptions sensitive;
        sensitive.caseSensitive = true;
        auto lower = find(term, "Cat", {term.firstLine(), -1}, TerminalSearchProvider::Direction::Forward, sensitive);
        QVERIFY(run(lower));
        QCOMPARE(lower.match().start.col, 12);

        auto previous = find(term, "cat", {term.endLine() - 1, term.columns()}, TerminalSearchProvider::Direction::Backward, whole);
        QVERIFY(run(previous));
        QCOMPARE(previous.match().start.line, term.endLine() - 2);
        QCOMPARE(previous.match().start.col, 0);
    }

    void unicodeClustersAndSoftWrappedRows() {
        Terminal term({5, 2, 20});
        term.feed("caf\xC3\xA9hello");
        auto wrapped = find(term, "\xC3\xA9he", {term.firstLine(), -1});
        QVERIFY(run(wrapped));
        QCOMPARE(wrapped.match().start.line, term.firstLine());
        QCOMPARE(wrapped.match().start.col, 3);
        QCOMPARE(wrapped.match().end.line, term.firstLine() + 1);
        QCOMPARE(wrapped.match().end.col, 0);
    }

    void searchRangeAndNoMatch() {
        Terminal term({10, 2, 20});
        term.feed("old\r\nvisible\r\nother");
        TerminalSearchOptions screen;
        screen.firstLine = term.screenTopLine();
        screen.endLine = term.endLine();
        auto visible = find(term, "visible", {term.screenTopLine(), -1}, TerminalSearchProvider::Direction::Forward, screen);
        QVERIFY(run(visible));
        auto excluded = find(term, "old", {term.screenTopLine(), -1}, TerminalSearchProvider::Direction::Forward, screen, false);
        QVERIFY(!run(excluded));
        QVERIFY(excluded.exhausted());
    }

    void hundredThousandLineSearchLatency() {
        Terminal term({32, 2, 100000});
        QByteArray output;
        output.reserve(2'000'000);
        for (int i = 0; i < 100000; ++i) {
            output += (i == 99999 ? "line target-marker\r\n" : "line ordinary-output\r\n");
        }
        term.feed(output.toStdString());
        TerminalSearchProvider search;
        search.begin(term, "target-marker", {}, {term.firstLine(), -1}, TerminalSearchProvider::Direction::Forward, true);
        QElapsedTimer timer;
        timer.start();
        QVERIFY(run(search));
        qInfo() << "100k-line search milliseconds:" << timer.elapsed();
        QCOMPARE(search.match().start.line, term.endLine() - 2);
    }
};

QTEST_GUILESS_MAIN(TerminalSearchTest)
#include "test_terminal_search.moc"
