// Phase 9 part 4: keyword highlighting (render-time decoration of visible rows, rule validation, runtime guard) and
// links (URL detection, OSC 8 in the engine, Ctrl+hover / Ctrl+click with confirmation, http/https only).
#include <QSignalSpy>
#include <QtTest>

#include "sessions/Pattern.h"
#include "sessions/Validation.h"
#include "terminal/TerminalSession.h"
#include "terminal/core/Terminal.h"
#include "ui/terminal/Highlighter.h"
#include "ui/terminal/PainterRenderer.h"
#include "ui/terminal/TerminalView.h"

using st::sessions::HighlightRule;
using st::ui::CellOverride;
using st::ui::Highlighter;
using st::ui::TerminalView;

namespace {
HighlightRule rule(std::string pattern, bool regex = false, std::uint32_t color = 0xFF0000) {
    HighlightRule r;
    r.pattern = std::move(pattern);
    r.regex = regex;
    r.color = color;
    return r;
}
std::vector<CellOverride> decorate(Highlighter& h, st::term::Terminal& t, int row) {
    std::vector<st::term::Cell> scratch;
    bool wrapped = false;
    const auto cells = t.line(t.screenTopLine() + row, scratch, wrapped);
    std::vector<CellOverride> out(cells.size());
    h.beginFrame();
    h.decorate(t.screenTopLine() + row, cells, t.clusters(), out);
    return out;
}
QString colsOn(const std::vector<CellOverride>& o) {
    QString s;
    for (std::size_t i = 0; i < o.size(); ++i) s += o[i].active ? QLatin1Char('#') : QLatin1Char('.');
    while (s.endsWith(QLatin1Char('.'))) s.chop(1);
    return s;
}
}  // namespace

class TestHighlight : public QObject {
    Q_OBJECT
private slots:
    // --------------------------------------------------------------------------------------------- rules
    void literalRuleIsCaseInsensitiveByDefault() {
        st::term::Terminal t({40, 3, 10});
        t.feed("An ERROR and an error");
        Highlighter h;
        h.setRules({rule("error")});
        const auto o = decorate(h, t, 0);
        QCOMPARE(colsOn(o), QString("...#####........#####"));
        QVERIFY(o[3].setForeground);
        QCOMPARE(st::term::colorKind(o[3].fg), st::term::ColorKind::Rgb);
        QCOMPARE(int(st::term::colorR(o[3].fg)), 0xFF);
    }

    void caseSensitiveRegexAndLaterRuleWins() {
        st::term::Terminal t({40, 3, 10});
        t.feed("id=123 ID=456");
        Highlighter h;
        auto r1 = rule(R"(id=\d+)", true, 0x00FF00);
        r1.caseSensitive = true;
        auto r2 = rule("23", false, 0x0000FF);
        r2.underline = true;
        h.setRules({r1, r2});
        const auto o = decorate(h, t, 0);
        QCOMPARE(colsOn(o), QString("######"));  // "ID=456" is not matched (case-sensitive)
        QCOMPARE(int(st::term::colorB(o[4].fg)), 0xFF);  // overlap: the later rule's colour
        QVERIFY(o[4].underline && !o[0].underline);
    }

    void wideCharactersMapToTheirColumns() {
        st::term::Terminal t({20, 2, 10});
        t.feed("中文 fail 中");
        Highlighter h;
        h.setRules({rule("fail")});
        QCOMPARE(colsOn(decorate(h, t, 0)), QString(".....####"));
    }

    void disabledAndEmptyRulesAreIgnored() {
        Highlighter h;
        auto off = rule("x");
        off.enabled = false;
        h.setRules({off, rule("")});
        QCOMPARE(h.activeRules(), 0);
    }

    void aRuleTooSlowOnRealOutputIsSwitchedOff() {
        st::term::Terminal t({200, 40, 10});
        for (int r = 0; r < 40; ++r) {
            t.feed(std::string(199, 'a') + "!");
            if (r + 1 < 40) t.feed(std::string_view("\r\n"));
        }
        Highlighter h;
        QStringList disabled;
        h.setDisabledCallback([&](const QString& p) { disabled << p; });
        // The first would be rejected when saved; here it slips through. The second is cheap (one match per row) even in
        // instrumented builds, so only the slow rule may be switched off.
        h.setRules({rule("(a+)+$", true), rule("!")});
        h.beginFrame();
        std::vector<st::term::Cell> scratch;
        for (int r = 0; r < 40; ++r) {  // one repaint of every row
            bool wrapped = false;
            const auto cells = t.line(t.screenTopLine() + r, scratch, wrapped);
            std::vector<CellOverride> out(cells.size());
            h.decorate(t.screenTopLine() + r, cells, t.clusters(), out);
        }
        QCOMPARE(disabled, QStringList{"(a+)+$"});
        QCOMPARE(h.activeRules(), 1);
    }

    void validationRejectsBadPatterns() {
        QVERIFY(!st::sessions::checkPattern("", false, false).ok);
        QVERIFY(!st::sessions::checkPattern("([", true, false).ok);
        QVERIFY(!st::sessions::checkPattern("x*", true, false).ok);  // matches empty text
        const auto slow = st::sessions::checkPattern("(a+)+$", true, false);
        QVERIFY(!slow.ok);
        QVERIFY(QString::fromStdString(slow.error).contains("too slow"));
        const auto fine = st::sessions::checkPattern(R"(\b\d{1,3}(\.\d{1,3}){3}\b)", true, false);
        QVERIFY2(fine.ok, fine.error.c_str());
        qInfo() << "IPv4 rule worst case" << fine.worstMicros << "us; (a+)+$" << slow.worstMicros << "us";
        st::sessions::TerminalProfile p;
        p.name = "x";
        p.highlights.assign(65, rule("x"));
        QVERIFY(!st::sessions::validate(p).empty());
        p.highlights = {rule("ok"), rule("(", true)};
        QVERIFY(!st::sessions::validate(p).empty());
    }

    void renderedPixelsUseTheRuleColour() {
        st::term::Terminal t({30, 2, 10});
        t.feed("ok FAILED ok");
        st::ui::PainterRenderer r;
        st::ui::TerminalFontConfig font;
        font.family = st::ui::defaultMonospaceFamily();
        font.pointSize = 14;
        r.setFont(font, 1.0);
        const auto& m = r.metrics();
        auto render = [&](st::ui::RowDecorator* d) {
            QImage img(int(30 * m.cellWidth) + 1, int(2 * m.cellHeight) + 1, QImage::Format_ARGB32);
            img.fill(Qt::black);
            QPainter p(&img);
            st::ui::FrameParams fp;
            fp.terminal = &t;
            fp.topLine = t.screenTopLine();
            fp.visibleRows = 2;
            fp.decorator = d;
            r.paint(p, QRectF(img.rect()), fp);
            p.end();
            return img;
        };
        auto countColour = [&](const QImage& img, int fromCol, int toCol, QRgb colour) {
            int n = 0;
            for (int y = 0; y < int(m.cellHeight); ++y)
                for (int x = int(fromCol * m.cellWidth); x < int(toCol * m.cellWidth); ++x) n += (img.pixel(x, y) & 0xFFFFFF) == (colour & 0xFFFFFF);
            return n;
        };
        Highlighter h;
        h.setRules({rule("failed", false, 0x00FF00)});
        h.beginFrame();
        const QImage plain = render(nullptr);
        const QImage marked = render(&h);
        QCOMPARE(countColour(plain, 3, 9, 0x00FF00), 0);
        QVERIFY(countColour(marked, 3, 9, 0x00FF00) > 5);
        QCOMPARE(countColour(marked, 0, 2, 0x00FF00), 0);  // "ok" untouched
    }

    // --------------------------------------------------------------------------------------------- links
    void urlsAreFoundWithSentencePunctuationTrimmed() {
        auto urls = [](const QString& s) {
            QStringList out;
            for (const auto& [a, b] : TerminalView::findUrls(s)) out << s.mid(a, b - a);
            return out;
        };
        QCOMPARE(urls("see https://example.com/a?b=1&c=2."), QStringList{"https://example.com/a?b=1&c=2"});
        QCOMPARE(urls("(docs: http://x.test/wiki/Foo_(bar)) and https://y.test,"),
                 (QStringList{"http://x.test/wiki/Foo_(bar)", "https://y.test"}));
        QCOMPARE(urls("\"https://quoted.test/p\""), QStringList{"https://quoted.test/p"});
        QVERIFY(urls("ftp://a.test file:///etc/passwd javascript:alert(1) ssh://h").isEmpty());
    }

    void osc8LinksAreRecordedAndBounded() {
        st::term::Terminal t({40, 3, 10});
        t.feed("a\x1b]8;;https://example.org/x\x1b\\link\x1b]8;;\x1b\\b");
        const auto& row = t.screen().row(0);
        QCOMPARE(int(row.cells[0].link), 0);
        QVERIFY(row.cells[1].link != 0);
        QCOMPARE(row.cells[4].link, row.cells[1].link);
        QCOMPARE(int(row.cells[5].link), 0);
        QCOMPARE(QString::fromLatin1(t.linkTarget(row.cells[1].link)), QString("https://example.org/x"));
        // The same target reuses its id; a URI with spaces or control characters is not recorded.
        t.feed("\x1b]8;id=7;https://example.org/x\x07z\x1b]8;;\x07");
        QCOMPARE(t.screen().row(0).cells[6].link, row.cells[1].link);
        t.feed("\x1b]8;;https://bad .test/\x07q\x1b]8;;\x07");
        QCOMPARE(int(t.screen().row(0).cells[7].link), 0);
        QCOMPARE(t.linkCount(), std::size_t(1));
        // Bounded at 4096 targets; ids that no cell or history line refers to are reclaimed when the table is full
        // (these links have no text, so nothing refers to them).
        std::string flood;
        for (int i = 0; i < 4200; ++i) flood += "\x1b]8;;https://h.test/" + std::to_string(i) + "\x07" + "\x1b]8;;\x07";
        t.feed(flood);
        QVERIFY(t.linkCount() <= 4096);
        QCOMPARE(QString::fromLatin1(t.linkTarget(t.screen().row(0).cells[1].link)), QString("https://example.org/x"));  // still on screen
        t.feed("\x1b]8;;https://after.test/\x07Y\x1b]8;;\x07");
        QVERIFY(t.screen().row(0).cells[8].link != 0);
    }

    // Phase 10: OSC 8 targets are kept in scrollback history, survive a reset, and an id is never reused while a line
    // still refers to it.
    void osc8LinksSurviveScrollingIntoHistory() {
        st::term::Terminal t({40, 3, 100});
        t.feed("plain \x1b]8;;https://example.org/hist\x1b\\linked\x1b]8;;\x1b\\ tail\r\n");
        for (int i = 0; i < 5; ++i) t.feed("filler\r\n");
        QVERIFY(t.scrollback().size() >= 1);
        std::vector<st::term::Cell> cells;
        bool wrapped = false;
        QVERIFY(t.scrollback().read(0, cells, wrapped));
        QCOMPARE(int(cells[5].link), 0);
        QVERIFY(cells[6].link != 0);
        QCOMPARE(cells[11].link, cells[6].link);
        QCOMPARE(int(cells[12].link), 0);
        QCOMPARE(QString::fromLatin1(t.linkTarget(cells[6].link)), QString("https://example.org/hist"));
        const std::uint16_t id = cells[6].link;
        t.feed("\x1b" "c");  // RIS: the screen is reset, history and its link targets stay valid
        QVERIFY(t.scrollback().read(0, cells, wrapped));
        QCOMPARE(QString::fromLatin1(t.linkTarget(cells[6].link)), QString("https://example.org/hist"));
        // Wide characters and styled text inside a link keep the id on both halves.
        t.feed("\x1b[31m\x1b]8;;https://w.test/\x07\xe4\xb8\xad\xe6\x96\x87\x1b]8;;\x07\x1b[0m\r\n\r\n\r\n\r\n");
        const std::size_t last = t.scrollback().size() - 1;
        bool found = false;
        for (std::size_t i = 0; i <= last && !found; ++i) {
            QVERIFY(t.scrollback().read(i, cells, wrapped));
            if (!cells.empty() && cells[0].cp == U'中') {
                found = true;
                QVERIFY(cells[0].link != 0 && cells[1].link == cells[0].link && cells[2].link == cells[0].link);
                QCOMPARE(QString::fromLatin1(t.linkTarget(cells[0].link)), QString("https://w.test/"));
            }
        }
        QVERIFY(found);
        // Flooding new targets reclaims unreferenced ids but never the one history still uses.
        std::string flood;
        for (int i = 0; i < 9000; ++i) flood += "\x1b]8;;https://f.test/" + std::to_string(i) + "\x07" + "\x1b]8;;\x07";
        t.feed(flood);
        QVERIFY(t.scrollback().read(0, cells, wrapped));
        QCOMPARE(cells[6].link, id);
        QCOMPARE(QString::fromLatin1(t.linkTarget(id)), QString("https://example.org/hist"));
    }

    // When every id is still referenced (4096 linked lines in history) new links are plain text, and the table is not
    // rescanned for every new link (at most once per 1000 history lines).
    void aFullLinkTableIsScannedRarely() {
        st::term::Terminal t({40, 3, 10000});
        std::string lines;
        for (int i = 0; i < 6000; ++i) lines += "\x1b]8;;https://u.test/" + std::to_string(i) + "\x07L\x1b]8;;\x07\r\n";
        t.feed(lines);
        QCOMPARE(t.linkCount(), std::size_t(4096));
        std::vector<st::term::Cell> cells;
        bool wrapped = false;
        QVERIFY(t.scrollback().read(t.scrollback().size() - 2, cells, wrapped));
        QCOMPARE(int(cells[0].link), 0);  // the 6000th link: no free id
        QVERIFY(t.scrollback().read(100, cells, wrapped));
        QCOMPARE(QString::fromLatin1(t.linkTarget(cells[0].link)), QString("https://u.test/100"));
        QVERIFY2(t.linkScans() <= 3, qPrintable(QString::number(t.linkScans())));
    }

    void ctrlHoverUnderlinesAndCtrlClickAsksFirst() {
        st::terminal::TerminalSession s({60, 5, 100});
        TerminalView v;
        v.setSession(&s);
        v.resize(700, 200);
        v.show();
        QVERIFY(QTest::qWaitForWindowExposed(&v));
        s.feedNow("go https://example.com/path?q=1 now\r\n"
                  "\x1b]8;;https://example.org/osc\x1b\\[click here]\x1b]8;;\x1b\\ \x1b]8;;file:///etc/passwd\x1b\\[local]\x1b]8;;\x1b\\");
        const auto& m = v.renderer().metrics();
        // The grid starts after the view's padding (Phase 12).
        auto at = [&](int col, int row) { return QPoint(v.padding() + int((col + 0.5) * m.cellWidth), v.padding() + int((row + 0.5) * m.cellHeight)); };
        const auto plain = v.linkAt(at(10, 0));
        QVERIFY(plain.has_value());
        QCOMPARE(plain->target, QString("https://example.com/path?q=1"));
        QCOMPARE(plain->startCol, 3);
        QVERIFY(!v.linkAt(at(1, 0)).has_value());
        const auto osc = v.linkAt(at(3, 1));
        QVERIFY(osc.has_value() && osc->fromOsc8);
        QCOMPARE(osc->target, QString("https://example.org/osc"));  // the full target, not the visible text
        QCOMPARE(osc->endCol, 11);
        QVERIFY(!v.linkAt(at(15, 1)).has_value());  // file: is never offered

        // Hover without Ctrl does nothing; with Ctrl the link is underlined.
        QTest::mouseMove(v.viewport(), at(10, 0));
        QVERIFY(!v.hoveredLink().has_value());
        QMouseEvent move(QEvent::MouseMove, QPointF(at(10, 0)), v.viewport()->mapToGlobal(QPointF(at(10, 0))), Qt::NoButton,
                         Qt::NoButton, Qt::ControlModifier);
        QApplication::sendEvent(v.viewport(), &move);
        QVERIFY(v.hoveredLink().has_value());

        QStringList asked, opened;
        bool answer = false;
        v.setLinkHandlers([&](const QString& t) { asked << t; return answer; }, [&](const QString& t) { opened << t; });
        QTest::mouseClick(v.viewport(), Qt::LeftButton, Qt::ControlModifier, at(5, 1));
        QCOMPARE(asked, QStringList{"https://example.org/osc"});
        QVERIFY(opened.isEmpty());  // declined
        answer = true;
        QTest::mouseClick(v.viewport(), Qt::LeftButton, Qt::ControlModifier, at(12, 0));
        QCOMPARE(opened, QStringList{"https://example.com/path?q=1"});
        QTest::mouseClick(v.viewport(), Qt::LeftButton, Qt::NoModifier, at(12, 0));  // no Ctrl: never opens
        QCOMPARE(opened.size(), 1);
        QTest::mouseClick(v.viewport(), Qt::LeftButton, Qt::ControlModifier, at(15, 1));  // file: link: nothing
        QCOMPARE(asked.size(), 2);

        // The profile's off-switch.
        v.setLinksEnabled(false);
        QVERIFY(!v.linkAt(at(10, 0)).has_value());
        QTest::mouseClick(v.viewport(), Qt::LeftButton, Qt::ControlModifier, at(12, 0));
        QCOMPARE(opened.size(), 1);
        v.setSession(nullptr);
    }
};

QTEST_MAIN(TestHighlight)
#include "test_highlight.moc"
