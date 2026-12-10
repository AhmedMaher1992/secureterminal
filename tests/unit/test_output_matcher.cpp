// Phase 12 part 1: the literal prefilter of OutputMatcher's regular-expression waits. A piece of output that lacks a
// literal every match must contain is ruled out without converting it to UTF-16 or running PCRE2. The prefilter must
// never change a result: the literals are derived conservatively (give up when unsure), and a randomized comparison
// with the prefilter switched off checks it.
#include <QRandomGenerator>
#include <QtTest>

#include "ui/OutputMatcher.h"

using st::ui::OutputMatcher;

namespace {

QStringList lits(const QString& pattern) {
    QStringList out;
    for (const QByteArray& l : OutputMatcher::requiredLiterals(pattern)) out << QString::fromUtf8(l);
    out.sort();
    return out;
}

}  // namespace

class OutputMatcherTest : public QObject {
    Q_OBJECT

private slots:
    void requiredLiterals_data() {
        QTest::addColumn<QString>("pattern");
        QTest::addColumn<QStringList>("expected");  // sorted
        QTest::newRow("prompt") << R"(^\w+@[\w.-]+:\S*[$#] $)" << QStringList{QStringLiteral(" "), QStringLiteral(":"), QStringLiteral("@")};
        QTest::newRow("plain") << "password:" << QStringList{QStringLiteral("password:")};
        QTest::newRow("escaped punctuation") << R"(\$ \[ok\])" << QStringList{QStringLiteral("$ [ok]")};
        QTest::newRow("optional char dropped") << "colou?r" << QStringList{QStringLiteral("colo"), QStringLiteral("r")};
        QTest::newRow("star dropped") << "ab*c" << QStringList{QStringLiteral("a"), QStringLiteral("c")};
        QTest::newRow("plus kept, run ends") << "ab+c" << QStringList{QStringLiteral("ab"), QStringLiteral("c")};
        QTest::newRow("brace min 0") << "ab{0,3}c" << QStringList{QStringLiteral("a"), QStringLiteral("c")};
        QTest::newRow("brace min 2") << "ab{2}c" << QStringList{QStringLiteral("ab"), QStringLiteral("c")};
        QTest::newRow("lazy") << "a+?b" << QStringList{QStringLiteral("a"), QStringLiteral("b")};
        QTest::newRow("group skipped") << "login(as)?: " << QStringList{QStringLiteral(": "), QStringLiteral("login")};
        QTest::newRow("non-capturing with alternation") << "(?:yes|no) done" << QStringList{QStringLiteral(" done")};
        QTest::newRow("class skipped") << "x[]a]y" << QStringList{QStringLiteral("x"), QStringLiteral("y")};
        QTest::newRow("escapes break runs") << R"(a\db\sc)" << QStringList{QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c")};
        QTest::newRow("unicode") << "Ã¼ber.ok" << QStringList{QStringLiteral("ok"), QStringLiteral("Ã¼ber")};
        QTest::newRow("only classes") << R"(\d+\s*\w)" << QStringList{};
        // Give up: no literal is reported at all.
        QTest::newRow("top-level alternation") << "abc|def" << QStringList{};
        QTest::newRow("inline caseless") << "(?i)password" << QStringList{};
        QTest::newRow("caseless group") << "(?i:x)password" << QStringList{};
        QTest::newRow("quoted") << R"(\Qa.b\E)" << QStringList{};
        QTest::newRow("hex escape") << R"(\x41BC)" << QStringList{};
        QTest::newRow("control escape") << R"(\cAB)" << QStringList{};
        QTest::newRow("property") << R"(\p{L}x)" << QStringList{};
        QTest::newRow("backreference") << R"((a)\1b)" << QStringList{};
        QTest::newRow("posix class") << "[[:alpha:]]x" << QStringList{};
        QTest::newRow("odd brace") << "a{b" << QStringList{};
        QTest::newRow("brace without min") << "ab{,2}" << QStringList{};
        QTest::newRow("verb") << "(*UCP)abc" << QStringList{};
        QTest::newRow("replacement char") << QString::fromUtf8("a\xEF\xBF\xBD") << QStringList{};
    }
    void requiredLiterals() {
        QFETCH(QString, pattern);
        QFETCH(QStringList, expected);
        QCOMPARE(lits(pattern), expected);
    }

    // Target R3 (build/p12/notes.md): with and without the prefilter, the same results and the same window after
    // every piece of output, for random patterns and random output cut into random chunks.
    void prefilterNeverChangesAResult() {
        QRandomGenerator rng(20261210);
        const QStringList tokens = {"a", "b", "@", ":", " ", "x", "\\.", "\\$", "\\w", "\\d", "\\s", "\\S", ".", "[ab]", "[^a]",
                                    "(ab)", "(?:a|b)", "(a|@)", "^", "$", "\\b", "Ã¼"};
        const QStringList quants = {"", "", "", "?", "*", "+", "{0,2}", "{1}", "{2,}", "+?"};
        const QByteArray alphabet = QByteArray("ab@:. x1$\n\n") + QByteArray("\xC3\xBC") + QByteArray("\x1b[1m");
        int cases = 0, matches = 0, skipped = 0;
        for (int round = 0; round < 16000; ++round) {
            QString pattern;
            const int n = 1 + rng.bounded(6);
            for (int i = 0; i < n; ++i) {
                pattern += tokens[rng.bounded(tokens.size())];
                pattern += quants[rng.bounded(quants.size())];
            }
            if (rng.bounded(10) == 0) pattern += QStringLiteral("|") + tokens[rng.bounded(tokens.size())];
            if (!QRegularExpression(pattern).isValid()) continue;
            OutputMatcher with, without;
            without.setPrefilterEnabled(false);
            with.setPattern(pattern, true);
            without.setPattern(pattern, true);
            const int chunks = 1 + rng.bounded(6);
            for (int c = 0; c < chunks; ++c) {
                QByteArray chunk;
                const int len = rng.bounded(300);
                for (int i = 0; i < len; ++i) chunk += alphabet[rng.bounded(alphabet.size())];
                const auto r1 = with.feed(chunk);
                const auto r2 = without.feed(chunk);
                if (r1 != r2 || with.window() != without.window() || with.active() != without.active()) {
                    QFAIL(qPrintable(QStringLiteral("pattern %1, chunk %2: results differ (%3 vs %4)")
                                         .arg(pattern, QString::fromLatin1(chunk.toPercentEncoding()))
                                         .arg(static_cast<int>(r1))
                                         .arg(static_cast<int>(r2))));
                }
                if (r1 == OutputMatcher::Result::Matched) {
                    ++matches;
                    with.setPattern(pattern, true);  // wait again, on what follows
                    without.setPattern(pattern, true);
                }
            }
            skipped += static_cast<int>(with.skippedPieces());
            ++cases;
        }
        qInfo("%d random cases, %d matches, %d pieces skipped by the prefilter", cases, matches, skipped);
        QVERIFY(cases >= 10000);
        QVERIFY(matches > 1000);
        QVERIFY(skipped > 1000);
    }

    // The ordinary case the prefilter is for: a prompt pattern during log output that never contains its literal.
    void promptPatternSkipsLogLinesAndStillMatches() {
        OutputMatcher m;
        m.setPattern(QStringLiteral(R"(^\w+@[\w.-]+:\S*[$#] $)"), true);
        QByteArray log;
        for (int i = 0; i < 2000; ++i) log += "2026-12-09 12:00:00 INFO worker handled request status=200 path=/api/v1/items\r\n";
        QCOMPARE(m.feed(log), OutputMatcher::Result::NoMatch);
        QVERIFY2(m.skippedPieces() > 30, qPrintable(QString::number(m.skippedPieces())));
        QCOMPARE(m.feed(QByteArray("\x1b[32mroot@web-1\x1b[0m:~# ")), OutputMatcher::Result::Matched);
        QVERIFY(!m.active());
    }
};

QTEST_GUILESS_MAIN(OutputMatcherTest)
#include "test_output_matcher.moc"
