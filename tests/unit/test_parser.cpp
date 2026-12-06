#include "TestSupport.h"

using namespace tt;

namespace {

// Records every event the parser emits, in a compact textual form.
struct Recorder : ParserSink {
    std::string log;

    void printAscii(const char* text, std::size_t n) override {
        log += "A(" + std::string(text, n) + ")";
    }
    void print(char32_t cp) override { log += "P(" + std::to_string(static_cast<unsigned>(cp)) + ")"; }
    void execute(std::uint8_t c) override { log += "X(" + std::to_string(c) + ")"; }
    void csi(const CsiParams& p, char f) override {
        log += "C(";
        if (p.prefix) {
            log += p.prefix;
        }
        for (int i = 0; i < p.count; ++i) {
            if (i > 0) {
                log += p.colonAt(i) ? ':' : ';';
            }
            log += p.has(i) ? std::to_string(p.values[i]) : "_";
        }
        if (p.intermediate) {
            log += p.intermediate;
        }
        log += f;
        log += ")";
    }
    void esc(std::string_view inter, char f) override {
        log += "E(" + std::string(inter) + f + ")";
    }
    void osc(std::string_view d) override { log += "O(" + std::string(d) + ")"; }
    void dcs(std::string_view d) override { log += "D(" + std::string(d) + ")"; }
};

std::string parse(std::string_view script, std::size_t chunk = 0) {
    Recorder rec;
    Parser parser(rec);
    const std::string bytes = S(script);
    if (chunk == 0) {
        parser.feed(bytes);
    } else {
        for (std::size_t i = 0; i < bytes.size(); i += chunk) {
            parser.feed(std::string_view(bytes).substr(i, chunk));
        }
    }
    return rec.log;
}

}  // namespace

class TestParser : public QObject {
    Q_OBJECT
private slots:
    void plainText() { COMPARE_TEXT(parse("Hello World"), "A(Hello World)"); }

    void controlCharacters() {
        COMPARE_TEXT(parse(R"(a\r\nb\tc\a)"), "A(a)X(13)X(10)A(b)X(9)A(c)X(7)");
    }

    void csiParameters() {
        COMPARE_TEXT(parse(R"(\e[H)"), "C(H)");
        COMPARE_TEXT(parse(R"(\e[1;2H)"), "C(1;2H)");
        COMPARE_TEXT(parse(R"(\e[;5H)"), "C(_;5H)");
        COMPARE_TEXT(parse(R"(\e[5;H)"), "C(5;_H)");
        COMPARE_TEXT(parse(R"(\e[?25l)"), "C(?25l)");
        COMPARE_TEXT(parse(R"(\e[>0c)"), "C(>0c)");
        COMPARE_TEXT(parse(R"(\e[2 q)"), "C(2 q)");
        COMPARE_TEXT(parse(R"(\e[!p)"), "C(!p)");
    }

    void colonSubParameters() {
        COMPARE_TEXT(parse(R"(\e[38:2::1:2:3m)"), "C(38:2:_:1:2:3m)");
        COMPARE_TEXT(parse(R"(\e[4:3m)"), "C(4:3m)");
    }

    void oscTerminators() {
        COMPARE_TEXT(parse(R"(\e]0;title\a)"), "O(0;title)");
        COMPARE_TEXT(parse(R"(\e]2;t\e\\)"), "O(2;t)E(\\)");
    }

    void escSequences() {
        COMPARE_TEXT(parse(R"(\e7\e8\eM\e(0\e#8)"), "E(7)E(8)E(M)E((0)E(#8)");
    }

    void dcsAndStringsAreSwallowed() {
        COMPARE_TEXT(parse(R"(\ePabc\e\\x)"), "D(abc)E(\\)A(x)");
        COMPARE_TEXT(parse(R"(\e_app data\e\\x)"), "E(\\)A(x)");
        COMPARE_TEXT(parse(R"(\e^pm\e\\x)"), "E(\\)A(x)");
        COMPARE_TEXT(parse(R"(\eXsos\e\\x)"), "E(\\)A(x)");
    }

    void cancelAbortsSequence() {
        COMPARE_TEXT(parse(R"(\e[12\x18X)"), "A(X)");
        COMPARE_TEXT(parse(R"(\e[12\x1a! Y)"), "A(! Y)");
        COMPARE_TEXT(parse(R"(\e]0;abc\x18Z)"), "A(Z)");
    }

    void escapeRestartsSequence() { COMPARE_TEXT(parse(R"(\e[12\e[3A)"), "C(3A)"); }

    void controlsInsideCsiExecuteImmediately() {
        COMPARE_TEXT(parse(R"(\e[1\n;2H)"), "X(10)C(1;2H)");
    }

    void invalidCsiIsIgnoredAndRecovers() {
        COMPARE_TEXT(parse(R"(\e[1?2mX)"), "A(X)");
        COMPARE_TEXT(parse(R"(\e[ 1mX)"), "A(X)");
        COMPARE_TEXT(parse(R"(\e[1;2;3mOK)"), "C(1;2;3m)A(OK)");
    }

    void hugeParametersAreClamped() {
        COMPARE_TEXT(parse(R"(\e[99999999999999A)"), "C(65535A)");
    }

    void tooManyParametersDoNotOverflow() {
        std::string seq = "\x1b[";
        for (int i = 0; i < 100; ++i) {
            seq += "1;";
        }
        seq += "m";
        Recorder rec;
        Parser parser(rec);
        parser.feed(seq);
        QVERIFY(rec.log.starts_with("C(1;1;1"));
    }

    void oversizedOscIsDropped() {
        std::string seq = "\x1b]0;" + std::string(Parser::kMaxOscLength * 2, 'x') + "\a" + "ok";
        Recorder rec;
        Parser parser(rec);
        parser.feed(seq);
        COMPARE_TEXT(rec.log, "A(ok)");
    }

    void incompleteSequenceWaitsForMoreInput() {
        Recorder rec;
        Parser parser(rec);
        parser.feed(std::string_view("\x1b[3", 3));
        QCOMPARE(tt::qs(rec.log), QString());
        QVERIFY(parser.state() == Parser::State::CsiParam);
        parser.feed(std::string_view("1m", 2));
        COMPARE_TEXT(rec.log, "C(31m)");
        QVERIFY(parser.state() == Parser::State::Ground);
    }

    void fragmentedInputMatchesWholeInput() {
        const char* script = R"(abc\e[1;31mred\e[0m\e]0;win\a\xc3\xa9\xe4\xb8\xad\e[2K\e(0q\e(Bxyz\r\n)";
        const std::string whole = parse(script);
        for (std::size_t chunk = 1; chunk <= 7; ++chunk) {
            // Printable runs may be split differently, so compare the semantic
            // content after removing the A(...) grouping.
            std::string a = whole;
            std::string b = parse(script, chunk);
            auto strip = [](std::string s) {
                std::string out;
                bool inRun = false;
                for (std::size_t i = 0; i < s.size(); ++i) {
                    if (!inRun && s.compare(i, 2, "A(") == 0) {
                        inRun = true;
                        ++i;
                    } else if (inRun && s[i] == ')') {
                        inRun = false;
                    } else if (inRun) {
                        out += "a" + std::to_string(static_cast<int>(s[i])) + ",";
                    } else {
                        out.push_back(s[i]);
                    }
                }
                return out;
            };
            QCOMPARE(tt::qs(strip(b)), tt::qs(strip(a)));
        }
    }

    void resetDiscardsPartialState() {
        Recorder rec;
        Parser parser(rec);
        parser.feed(std::string_view("\x1b]0;abc", 7));
        parser.reset();
        parser.feed("x");
        COMPARE_TEXT(rec.log, "A(x)");
    }
};

QTEST_APPLESS_MAIN(TestParser)
#include "test_parser.moc"
