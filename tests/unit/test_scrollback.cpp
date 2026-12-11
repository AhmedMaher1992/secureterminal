#include <random>

#ifdef _WIN32
#define PSAPI_VERSION 2
#include <windows.h>
#include <psapi.h>
#endif

#include "TestSupport.h"

using namespace tt;

namespace {

std::vector<Cell> makeLine(const std::string& text, Style style = {}) {
    std::vector<Cell> cells;
    for (const char c : text) {
        Cell cell;
        cell.cp = static_cast<unsigned char>(c);
        cell.fg = style.fg;
        cell.bg = style.bg;
        cell.attrs = style.attrs;
        cells.push_back(cell);
    }
    return cells;
}

std::string textOf(const std::vector<Cell>& cells, const ClusterTable& clusters) {
    std::string out;
    for (const Cell& c : cells) {
        if (!c.isContinuation()) {
            appendCellText(out, c, clusters);
        }
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out;
}

}  // namespace

class TestScrollback : public QObject {
    Q_OBJECT
private slots:
    // Phase 13 (rc2 review 2.5): the line index keeps order across its wrap-around, through evictions, popBack, a lower
    // and a higher line limit, and clear.
    void lineIndexKeepsOrderAcrossWrapAndLimitChanges() {
        ClusterTable clusters;
        Scrollback sb(clusters, 1500);
        const auto text = [&](std::size_t i) {
            std::vector<Cell> out;
            bool w = false;
            return sb.read(i, out, w) ? textOf(out, clusters) : std::string("<none>");
        };
        for (int i = 0; i < 5000; ++i) sb.push(makeLine("line " + std::to_string(i)), i % 3 == 0);
        QCOMPARE(sb.size(), std::size_t{1500});
        QCOMPARE(sb.evicted(), std::uint64_t{3500});
        QCOMPARE(text(0), std::string("line 3500"));
        QCOMPARE(text(1499), std::string("line 4999"));
        std::vector<Cell> out;
        bool wrapped = false;
        QVERIFY(sb.popBack(out, wrapped));
        QCOMPARE(textOf(out, clusters), std::string("line 4999"));
        QCOMPARE(wrapped, 4999 % 3 == 0);
        sb.push(makeLine("again"), false);
        QCOMPARE(text(1499), std::string("again"));
        sb.setMaxLines(100);  // lower: the oldest go, order stays
        QCOMPARE(sb.size(), std::size_t{100});
        QCOMPARE(text(0), std::string("line 4900"));
        QCOMPARE(text(99), std::string("again"));
        sb.setMaxLines(3000);  // higher: grows again
        for (int i = 0; i < 2000; ++i) sb.push(makeLine("more " + std::to_string(i)), false);
        QCOMPARE(sb.size(), std::size_t{2100});
        QCOMPARE(text(0), std::string("line 4900"));
        QCOMPARE(text(2099), std::string("more 1999"));
        for (std::size_t i = 1; i < sb.size(); ++i) {
            if (i < 100) continue;
            QCOMPARE(text(i), "more " + std::to_string(i - 100));
        }
        sb.clear();
        QCOMPARE(sb.size(), std::size_t{0});
        sb.push(makeLine("after clear"), false);
        QCOMPARE(text(0), std::string("after clear"));
    }

    // Phase 13 (rc2 review 2.5): at a full default history the line index costs about one LineRef (8 bytes) per line.
    // rc2's std::deque<LineRef> cost 30-35 bytes (bench_terminal scenario I); the limit leaves room for heap noise.
    void lineIndexCostsAboutEightBytesPerLine() {
#if defined(__SANITIZE_ADDRESS__)
        QSKIP("process memory is not a measure of the index under AddressSanitizer (redzones and the quarantine of freed "
              "blocks inflate it); measured in the Debug and Release builds");
#else
        const auto privateBytes = [] {
            PROCESS_MEMORY_COUNTERS_EX pmc{};
            GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof pmc);
            return static_cast<double>(pmc.PrivateUsage);
        };
        constexpr std::size_t kKept = 100000;
        ClusterTable clusters;
        const std::vector<Cell> empty(80);
        const double before = privateBytes();
        auto sb = std::make_unique<Scrollback>(clusters, kKept);
        for (std::size_t i = 0; i < 3 * kKept; ++i) sb->push(empty, false);
        const double total = privateBytes() - before;
        const double chunks = static_cast<double>(sb->memoryBytes()) - 8.0 * static_cast<double>(kKept + 1);
        const double index = (total - chunks) / static_cast<double>(kKept);
        qInfo("empty lines: %.1f bytes per line in total, of which the line index %.1f", total / kKept, index);
        QVERIFY2(index <= 12.0, qPrintable(QStringLiteral("line index %1 bytes per line").arg(index)));
#endif
    }

    void appendAndRead() {
        ClusterTable clusters;
        Scrollback sb(clusters, 100);
        sb.push(makeLine("first"), false);
        sb.push(makeLine("second"), true);
        QCOMPARE(sb.size(), std::size_t{2});
        std::vector<Cell> out;
        bool wrapped = true;
        QVERIFY(sb.read(0, out, wrapped));
        COMPARE_TEXT(textOf(out, clusters), "first");
        QVERIFY(!wrapped);
        QVERIFY(sb.read(1, out, wrapped));
        COMPARE_TEXT(textOf(out, clusters), "second");
        QVERIFY(wrapped);
        QVERIFY(!sb.read(2, out, wrapped));
    }

    void trailingBlanksAreTrimmedAndEmptyLinesWork() {
        ClusterTable clusters;
        Scrollback sb(clusters, 10);
        sb.push(makeLine("ab      "), false);
        sb.push(std::vector<Cell>(80), false);
        sb.push(std::span<const Cell>{}, false);
        std::vector<Cell> out;
        bool w = false;
        sb.read(0, out, w);
        QCOMPARE(out.size(), std::size_t{2});
        sb.read(1, out, w);
        QCOMPARE(out.size(), std::size_t{0});
        sb.read(2, out, w);
        QCOMPARE(out.size(), std::size_t{0});
    }

    void stylesRoundTripAsSparseRuns() {
        ClusterTable clusters;
        Scrollback sb(clusters, 10);
        std::vector<Cell> line = makeLine("plain");
        for (const Cell& c : makeLine("RED", Style{indexedColor(1), kDefaultColor, attr::Bold})) {
            line.push_back(c);
        }
        for (const Cell& c : makeLine("tc", Style{rgbColor(1, 2, 3), rgbColor(4, 5, 6), attr::Underline | attr::Inverse})) {
            line.push_back(c);
        }
        for (const Cell& c : makeLine("end")) {
            line.push_back(c);
        }
        sb.push(line, false);
        std::vector<Cell> out;
        bool w = false;
        sb.read(0, out, w);
        QCOMPARE(out.size(), line.size());
        for (std::size_t i = 0; i < line.size(); ++i) {
            QCOMPARE(out[i].cp, line[i].cp);
            QCOMPARE(out[i].fg, line[i].fg);
            QCOMPARE(out[i].bg, line[i].bg);
            QCOMPARE(static_cast<int>(out[i].attrs), static_cast<int>(line[i].attrs));
        }
    }

    void coloredBlankCellsAreNotTrimmed() {
        ClusterTable clusters;
        Scrollback sb(clusters, 10);
        std::vector<Cell> line = makeLine("x");
        Cell bgCell = Cell::blank(indexedColor(4));
        line.push_back(bgCell);
        line.push_back(bgCell);
        sb.push(line, false);
        std::vector<Cell> out;
        bool w = false;
        sb.read(0, out, w);
        QCOMPARE(out.size(), std::size_t{3});
        QCOMPARE(out[2].bg, indexedColor(4));
    }

    void oldestLinesAreEvictedFirst() {
        ClusterTable clusters;
        Scrollback sb(clusters, 3);
        for (int i = 0; i < 10; ++i) {
            sb.push(makeLine("line" + std::to_string(i)), false);
        }
        QCOMPARE(sb.size(), std::size_t{3});
        QCOMPARE(sb.evicted(), std::uint64_t{7});
        std::vector<Cell> out;
        bool w = false;
        sb.read(0, out, w);
        COMPARE_TEXT(textOf(out, clusters), "line7");
        sb.read(2, out, w);
        COMPARE_TEXT(textOf(out, clusters), "line9");
    }

    void shrinkingTheLimitTrims() {
        ClusterTable clusters;
        Scrollback sb(clusters, 100);
        for (int i = 0; i < 50; ++i) {
            sb.push(makeLine("l" + std::to_string(i)), false);
        }
        sb.setMaxLines(10);
        QCOMPARE(sb.size(), std::size_t{10});
        std::vector<Cell> out;
        bool w = false;
        sb.read(0, out, w);
        COMPARE_TEXT(textOf(out, clusters), "l40");
    }

    void zeroLimitDisablesHistory() {
        ClusterTable clusters;
        Scrollback sb(clusters, 0);
        sb.push(makeLine("x"), false);
        QCOMPARE(sb.size(), std::size_t{0});
    }

    void popBackReturnsNewestAndFreesSpace() {
        ClusterTable clusters;
        Scrollback sb(clusters, 100);
        sb.push(makeLine("a"), false);
        sb.push(makeLine("b"), true);
        std::vector<Cell> out;
        bool w = false;
        QVERIFY(sb.popBack(out, w));
        COMPARE_TEXT(textOf(out, clusters), "b");
        QVERIFY(w);
        QCOMPARE(sb.size(), std::size_t{1});
        sb.push(makeLine("c"), false);
        QVERIFY(sb.popBack(out, w));
        COMPARE_TEXT(textOf(out, clusters), "c");
        QVERIFY(sb.popBack(out, w));
        COMPARE_TEXT(textOf(out, clusters), "a");
        QVERIFY(!sb.popBack(out, w));
    }

    void clearReleasesEverything() {
        ClusterTable clusters;
        Scrollback sb(clusters, 1000000);
        for (int i = 0; i < 20000; ++i) {
            sb.push(makeLine(std::string(80, 'x')), false);
        }
        QVERIFY(sb.memoryBytes() > 1000000);
        sb.clear();
        QCOMPARE(sb.size(), std::size_t{0});
        QVERIFY(sb.memoryBytes() < Scrollback::kChunkBytes);
        sb.push(makeLine("again"), false);
        QCOMPARE(sb.size(), std::size_t{1});
    }

    void memoryStaysBoundedWhileStreaming() {
        ClusterTable clusters;
        Scrollback sb(clusters, 1000);
        std::size_t peak = 0;
        for (int i = 0; i < 300000; ++i) {
            sb.push(makeLine("some typical log line number " + std::to_string(i) + " with text"), false);
            peak = std::max(peak, sb.memoryBytes());
        }
        QCOMPARE(sb.size(), std::size_t{1000});
        // 1000 lines of ~45 bytes must not retain megabytes of chunks.
        QVERIFY2(peak < 2U * Scrollback::kChunkBytes + 64000, qPrintable(QString::number(peak)));
    }

    void randomizedStressMatchesReferenceModel() {
        ClusterTable clusters;
        Scrollback sb(clusters, 500);
        std::mt19937 rng(12345);
        std::deque<std::string> model;
        for (int i = 0; i < 20000; ++i) {
            const int op = static_cast<int>(rng() % 10);
            if (op < 8) {
                std::string text(rng() % 120, 'a');
                for (char& c : text) {
                    c = static_cast<char>('a' + rng() % 26);
                }
                while (!text.empty() && text.back() == ' ') {
                    text.pop_back();
                }
                sb.push(makeLine(text), false);
                model.push_back(text);
                if (model.size() > 500) {
                    model.pop_front();
                }
            } else if (!model.empty()) {
                std::vector<Cell> out;
                bool w = false;
                QVERIFY(sb.popBack(out, w));
                QCOMPARE(tt::qs(textOf(out, clusters)), tt::qs(model.back()));
                model.pop_back();
            }
        }
        QCOMPARE(sb.size(), model.size());
        for (std::size_t i = 0; i < model.size(); i += 17) {
            std::vector<Cell> out;
            bool w = false;
            sb.read(i, out, w);
            QCOMPARE(tt::qs(textOf(out, clusters)), tt::qs(model[i]));
        }
    }

    // ------------------------------------------------ through the Terminal
    void lineIdsAreStableAcrossEviction() {
        TerminalHarness h(10, 3, 5);
        for (int i = 0; i < 40; ++i) {
            h.feed("row" + std::to_string(i) + "\r\n");
        }
        const Terminal& t = h.term();
        QCOMPARE(t.scrollbackSize(), std::size_t{5});
        const auto first = t.firstLine();
        QCOMPARE(first, std::int64_t{static_cast<std::int64_t>(t.scrollback().evicted())});
        // 41 lines have scrolled out in total (rows 0..39 + the blank one) minus 3 on screen.
        for (std::int64_t id = first; id < t.screenTopLine(); ++id) {
            COMPARE_TEXT(h.lineText(id), "row" + std::to_string(id));
        }
        COMPARE_TEXT(h.lineText(t.screenTopLine() - 1), "row" + std::to_string(t.screenTopLine() - 1));
    }

    void historyOfAMillionLines() {
        TerminalHarness h(80, 24, 1000000);
        std::string chunk;
        for (int i = 0; i < 1000; ++i) {
            chunk += "log line " + std::to_string(i) + " the quick brown fox jumps over the lazy dog\r\n";
        }
        for (int i = 0; i < 100; ++i) {  // 100k lines keeps the Debug build fast
            h.feed(chunk);
        }
        QCOMPARE(h.term().scrollbackSize(), std::size_t{100000 - 23});
        COMPARE_TEXT(h.lineText(h.term().firstLine()), "log line 0 the quick brown fox jumps over the lazy dog");
        VERIFY_INVARIANTS(h.term());
    }

#ifdef _WIN32
    // Leak check without a leak detector: repeatedly build and destroy terminals
    // holding large history; committed private memory must not keep growing.
    void noMemoryGrowthAcrossRepeatedFillAndDestroy() {
        const auto privateMB = [] {
            PROCESS_MEMORY_COUNTERS_EX pmc{};
            GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc));
            return static_cast<double>(pmc.PrivateUsage) / (1024.0 * 1024.0);
        };
        const std::string chunk = [] {
            std::string s;
            for (int i = 0; i < 1000; ++i) {
                s += "\x1b[3" + std::to_string(i % 8) + "m中文 line " + std::to_string(i) + " e\u0301 the quick brown fox\x1b[0m\r\n";
            }
            return s;
        }();
        auto cycle = [&] {
            TerminalHarness h(100, 30, 200000);
            for (int i = 0; i < 100; ++i) {
                h.feed(chunk);
            }
            h.term().resize(40, 10);
            h.term().resize(100, 30);
            h.term().clearScrollback();
        };
        cycle();  // warm up allocator pools
        const double baseline = privateMB();
        for (int i = 0; i < 8; ++i) {
            cycle();
        }
        const double growth = privateMB() - baseline;
        QVERIFY2(growth < 25.0, qPrintable(QString("private memory grew by %1 MB").arg(growth)));
    }
#endif

    void generationAdvancesOnlyWhenLinesEnterHistory() {
        TerminalHarness h(10, 3, 100);
        const auto g0 = h.term().scrollbackGeneration();
        h.feed("a\r\nb");
        QCOMPARE(h.term().scrollbackGeneration(), g0);
        h.feed("\r\nc\r\nd");
        QVERIFY(h.term().scrollbackGeneration() > g0);
    }

    void scrollbackCanBeDisabled() {
        TerminalHarness h(10, 3, 0);
        h.feed("1\r\n2\r\n3\r\n4\r\n5");
        QCOMPARE(h.term().scrollbackSize(), std::size_t{0});
        COMPARE_TEXT(h.screenText(), "3\n4\n5");
    }

    void wrappedFlagSurvivesInHistory() {
        TerminalHarness h(5, 2, 100);
        h.feed("abcdefghij\r\nx\r\ny");  // "abcde" wraps into "fghij"
        std::vector<Cell> scratch;
        bool wrapped = false;
        (void)h.term().line(h.term().firstLine(), scratch, wrapped);
        QVERIFY(wrapped);
    }

    // Phase 10: OSC 8 link ids are stored in history as sparse runs. Lines without links cost nothing extra; a line with
    // one link costs 10 bytes more (2-byte count plus a start and an end run of 4 bytes). Measured over 100,000 lines of
    // 80 characters; the per-line numbers are printed for the report.
    void linkRunsCostOnlyLinesThatHaveLinks() {
        auto bytesPerLine = [](int linksPerLine) {
            ClusterTable clusters;
            Scrollback sb(clusters, 200000);
            std::vector<Cell> row(80);
            for (int c = 0; c < 80; ++c) row[static_cast<std::size_t>(c)].cp = static_cast<char32_t>('a' + c % 26);
            for (int l = 0; l < linksPerLine; ++l) {
                for (int c = 10 + l * 20; c < 20 + l * 20; ++c) row[static_cast<std::size_t>(c)].link = static_cast<std::uint16_t>(l + 1);
            }
            for (int i = 0; i < 100000; ++i) sb.push(row, false);
            return static_cast<double>(sb.memoryBytes()) / 100000.0;
        };
        const double none = bytesPerLine(0);
        const double one = bytesPerLine(1);
        const double three = bytesPerLine(3);
        qInfo("history bytes per 80-column line: %.1f without links, %.1f with one link, %.1f with three links", none, one, three);
        QVERIFY(none <= 101.0);              // Phase 1 budget: 84-101 bytes per plain line
        QVERIFY(one - none <= 16.0);         // T6: at most 16 bytes per linked line (the target is stored once)
        QVERIFY(three - none <= 2 + 6 * 4 + 6.0);

        // The ids come back exactly where they were.
        ClusterTable clusters;
        Scrollback sb(clusters, 10);
        std::vector<Cell> row(30);
        for (int c = 0; c < 30; ++c) row[static_cast<std::size_t>(c)].cp = U'x';
        for (int c = 3; c < 8; ++c) row[static_cast<std::size_t>(c)].link = 7;
        for (int c = 8; c < 12; ++c) row[static_cast<std::size_t>(c)].link = 9;
        sb.push(row, false);
        std::vector<Cell> out;
        bool wrapped = false;
        QVERIFY(sb.read(0, out, wrapped));
        for (int c = 0; c < 30; ++c) {
            const int expected = c >= 3 && c < 8 ? 7 : (c >= 8 && c < 12 ? 9 : 0);
            QCOMPARE(int(out[static_cast<std::size_t>(c)].link), expected);
        }
        std::vector<bool> used(16, false);
        sb.collectLinkIds(used);
        QVERIFY(used[7] && used[9] && !used[1]);
        QVERIFY(sb.popBack(out, wrapped));  // reflow pulls lines back with their links
        QCOMPARE(int(out[4].link), 7);
    }
};

QTEST_APPLESS_MAIN(TestScrollback)
#include "test_scrollback.moc"
