#include <random>

#include "TestSupport.h"

using namespace tt;

// Deterministic fuzzing: malformed and hostile input must never crash the
// engine or break its structural invariants. The same driver is available to
// libFuzzer through tests/fuzz/fuzz_parser.cpp.
namespace {

std::string randomBytes(std::mt19937& rng, std::size_t n) {
    std::string s(n, '\0');
    for (char& c : s) {
        c = static_cast<char>(rng() & 0xFF);
    }
    return s;
}

std::string randomSequence(std::mt19937& rng) {
    static const char* const finals = "ABCDEFGHIJKLMPSTXZ@`abcdefghlmnpqrstu";
    static const char* const privates = "?>=<";
    std::string s = "\x1b";
    switch (rng() % 8) {
        case 0: s += "["; break;
        case 1: s += "]"; break;
        case 2: s += "P"; break;
        case 3: s += "(" + std::string(1, "0B"[rng() % 2]); return s;
        case 4: s += std::string(1, "78DEHMc=>"[rng() % 9]); return s;
        default: s += "["; break;
    }
    if (s.back() == ']' || s.back() == 'P') {
        s += std::to_string(rng() % 12) + ";" + randomBytes(rng, rng() % 30);
        s += (rng() % 2) ? "\a" : "\x1b\\";
        return s;
    }
    if (rng() % 3 == 0) {
        s.push_back(privates[rng() % 4]);
    }
    const int params = static_cast<int>(rng() % 6);
    for (int i = 0; i < params; ++i) {
        if (i > 0) {
            s.push_back(rng() % 5 == 0 ? ':' : ';');
        }
        switch (rng() % 4) {
            case 0: break;
            case 1: s += std::to_string(rng() % 300); break;
            case 2: s += std::to_string(rng()); break;
            default: s += std::to_string(rng() % 10); break;
        }
    }
    if (rng() % 8 == 0) {
        s.push_back(static_cast<char>(0x20 + rng() % 16));
    }
    s.push_back(finals[rng() % std::char_traits<char>::length(finals)]);
    return s;
}

std::string randomStream(std::mt19937& rng, std::size_t approx) {
    static const char* const words[] = {"hello", "中文", "e\u0301", "\r\n", "\t", "\b", "😀", "مرحبا", " ", "x"};
    std::string s;
    while (s.size() < approx) {
        switch (rng() % 4) {
            case 0: s += randomBytes(rng, 1 + rng() % 8); break;
            case 1:
            case 2: s += randomSequence(rng); break;
            default: s += words[rng() % 10]; break;
        }
    }
    return s;
}

void exerciseLineSource(const Terminal& t) {
    std::vector<Cell> scratch;
    bool wrapped = false;
    for (std::int64_t id = t.firstLine(); id < t.endLine(); id += 1 + (t.endLine() - t.firstLine()) / 64) {
        (void)t.line(id, scratch, wrapped);
    }
    Selection sel;
    sel.selectAll(t);
    (void)sel.text(t);
}

}  // namespace

class TestFuzz : public QObject {
    Q_OBJECT
private slots:
    void randomBytesNeverBreakInvariants() {
        std::mt19937 rng(1);
        for (int iter = 0; iter < 300; ++iter) {
            TerminalHarness h(static_cast<int>(1 + rng() % 100), static_cast<int>(1 + rng() % 40), 50);
            const std::string data = randomBytes(rng, 200 + rng() % 2000);
            h.feed(data);
            const QString why = checkInvariants(h.term());
            QVERIFY2(why.isEmpty(), qPrintable(QString("iteration %1: %2").arg(iter).arg(why)));
        }
    }

    void randomEscapeSequencesNeverBreakInvariants() {
        std::mt19937 rng(2);
        for (int iter = 0; iter < 400; ++iter) {
            TerminalHarness h(static_cast<int>(1 + rng() % 120), static_cast<int>(1 + rng() % 50), 100);
            const std::string data = randomStream(rng, 500 + rng() % 4000);
            // Deliver in random-sized pieces to exercise every parser boundary.
            std::size_t pos = 0;
            while (pos < data.size()) {
                const std::size_t n = 1 + rng() % 97;
                h.feed(std::string_view(data).substr(pos, n));
                pos += n;
                if (rng() % 40 == 0) {
                    h.term().resize(static_cast<int>(1 + rng() % 120), static_cast<int>(1 + rng() % 50));
                }
            }
            const QString why = checkInvariants(h.term());
            QVERIFY2(why.isEmpty(), qPrintable(QString("iteration %1: %2").arg(iter).arg(why)));
            exerciseLineSource(h.term());
        }
    }

    void chunkingNeverChangesTheResult() {
        std::mt19937 rng(3);
        for (int iter = 0; iter < 60; ++iter) {
            const std::string data = randomStream(rng, 800);
            TerminalHarness whole(40, 12, 100);
            whole.feed(data);
            TerminalHarness pieces(40, 12, 100);
            std::size_t pos = 0;
            while (pos < data.size()) {
                const std::size_t n = 1 + rng() % 13;
                pieces.feed(std::string_view(data).substr(pos, n));
                pos += n;
            }
            QCOMPARE(tt::qs(pieces.screenText()), tt::qs(whole.screenText()));
            QCOMPARE(pieces.term().cursor().row, whole.term().cursor().row);
            QCOMPARE(pieces.term().cursor().col, whole.term().cursor().col);
        }
    }

    void pathologicalInputs() {
        TerminalHarness h(80, 24, 100);
        h.feed(std::string(100000, '\x1b'));
        h.feed("\x1b[" + std::string(100000, ';') + "m");
        h.feed("\x1b]0;" + std::string(1000000, 'a') + "\a");
        h.feed("\x1bP" + std::string(1000000, 'a') + "\x1b\\");
        h.feed("\x1b[999999999999999999999;999999999999999999999H");
        h.feed("\x1b[999999999@\x1b[999999999P\x1b[999999999L\x1b[999999999M\x1b[999999999S\x1b[999999999T");
        h.feed("\x1b[999999999X\x1b[999999999b");
        h.feed(std::string(100000, '\xE4'));
        h.feed("\x1b[m ok");
        VERIFY_INVARIANTS(h.term());
        QVERIFY(h.term().title().size() <= 1024);
    }

    void recoversAfterGarbage() {
        std::mt19937 rng(9);
        TerminalHarness h(40, 5);
        h.feed(randomBytes(rng, 5000));
        h.feedScript(R"(\ec\e[H\e[2J)");
        h.feed("recovered");
        COMPARE_TEXT(h.rowText(0), "recovered");
    }
};

QTEST_APPLESS_MAIN(TestFuzz)
#include "test_fuzz.moc"
