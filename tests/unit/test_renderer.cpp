#include <QImage>
#include <QPainter>
#include <QtTest>

#include "terminal/core/Harness.h"
#include "ui/terminal/PainterRenderer.h"

using namespace st::ui;
using namespace st::term;

namespace {

constexpr QRgb kSentinel = 0xFFFF00FF;

struct Frame {
    QImage image;
    qreal dpr;
};

QRgb pixelAt(const QImage& img, qreal dpr, qreal x, qreal y) {
    return img.pixel(static_cast<int>(x * dpr), static_cast<int>(y * dpr));
}

// Renders the screen of `term` (optionally scrolled) into an image.
Frame render(PainterRenderer& r, const Terminal& term, qreal dpr, const Selection* sel = nullptr,
             bool cursor = false, bool focused = true, std::int64_t topLine = INT64_MIN, QRectF clip = {}) {
    const CellMetrics& m = r.metrics();
    const int w = static_cast<int>(std::ceil(term.cols() * m.cellWidth * dpr));
    const int h = static_cast<int>(std::ceil(term.rows() * m.cellHeight * dpr));
    Frame f{QImage(w, h, QImage::Format_ARGB32_Premultiplied), dpr};
    f.image.setDevicePixelRatio(dpr);
    f.image.fill(kSentinel);
    QPainter p(&f.image);
    FrameParams fp;
    fp.terminal = &term;
    fp.selection = sel;
    fp.topLine = topLine == INT64_MIN ? term.screenTopLine() : topLine;
    fp.visibleRows = term.rows();
    fp.showCursor = cursor;
    fp.cursorFocused = focused;
    r.paint(p, clip.isNull() ? QRectF(0, 0, w / dpr, h / dpr) : clip, fp);
    return f;
}

int countNonBackground(const QImage& img, qreal dpr, const QRectF& area, QRgb bg) {
    int n = 0;
    for (int y = static_cast<int>(area.top() * dpr); y < static_cast<int>(area.bottom() * dpr); ++y) {
        for (int x = static_cast<int>(area.left() * dpr); x < static_cast<int>(area.right() * dpr); ++x) {
            n += img.pixel(x, y) != bg ? 1 : 0;
        }
    }
    return n;
}

QRectF cellRect(const CellMetrics& m, int row, int col, int cells = 1) {
    return QRectF(col * m.cellWidth, row * m.cellHeight, cells * m.cellWidth, m.cellHeight);
}

TerminalFontConfig testFont(qreal size = 11) {
    TerminalFontConfig c;
    c.family = defaultMonospaceFamily();
    c.pointSize = size;
    return c;
}

}  // namespace

class TestRenderer : public QObject {
    Q_OBJECT
private slots:
    void cellMetricsAreWholeDevicePixels_data() {
        QTest::addColumn<double>("dpr");
        QTest::newRow("1.0") << 1.0;
        QTest::newRow("1.25") << 1.25;
        QTest::newRow("1.5") << 1.5;
        QTest::newRow("2.0") << 2.0;
    }
    void cellMetricsAreWholeDevicePixels() {
        QFETCH(double, dpr);
        const CellMetrics m = measureCell(testFont(), dpr);
        QVERIFY(m.cellWidth > 0 && m.cellHeight > 0);
        QVERIFY(std::abs(m.cellWidth * dpr - std::round(m.cellWidth * dpr)) < 1e-6);
        QVERIFY(std::abs(m.cellHeight * dpr - std::round(m.cellHeight * dpr)) < 1e-6);
        QVERIFY(m.baseline > 0 && m.baseline <= m.cellHeight);
        QVERIFY(m.ascent > 0 && m.descent >= 0);
    }

    void fontSizeAndSpacingChangeGeometry() {
        const CellMetrics small = measureCell(testFont(9), 1.0);
        const CellMetrics large = measureCell(testFont(18), 1.0);
        QVERIFY(large.cellWidth > small.cellWidth);
        QVERIFY(large.cellHeight > small.cellHeight);
        TerminalFontConfig spaced = testFont(11);
        spaced.lineSpacing = 1.5;
        QVERIFY(measureCell(spaced, 1.0).cellHeight > measureCell(testFont(11), 1.0).cellHeight * 1.3);
    }

    void fontFacesFollowConfig() {
        TerminalFontConfig c = testFont();
        QVERIFY(makeTerminalFont(c, true, false).bold());
        QVERIFY(makeTerminalFont(c, false, true).italic());
        c.useBold = false;
        c.useItalic = false;
        QVERIFY(!makeTerminalFont(c, true, true).bold());
        QVERIFY(!makeTerminalFont(c, true, true).italic());
    }

    void blankTerminalIsBackgroundColored() {
        PainterRenderer r;
        r.setFont(testFont(), 1.0);
        TerminalHarness h(10, 4);
        const Frame f = render(r, h.term(), 1.0);
        const QRgb bg = r.palette().background;
        QCOMPARE(pixelAt(f.image, 1, 3, 3), bg);
        QCOMPARE(pixelAt(f.image, 1, f.image.width() - 2, f.image.height() - 2), bg);
        QCOMPARE(countNonBackground(f.image, 1, QRectF(0, 0, f.image.width(), f.image.height()), bg), 0);
    }

    void backgroundColorsAreDrawnPerCell() {
        PainterRenderer r;
        r.setFont(testFont(), 1.0);
        TerminalHarness h(10, 3);
        h.feedScript(R"(\e[41m  \e[0m \e[48;2;10;20;30m  \e[0m\e[104m \e[0m)");
        const Frame f = render(r, h.term(), 1.0);
        const CellMetrics& m = r.metrics();
        const QRectF c0 = cellRect(m, 0, 0);
        QCOMPARE(pixelAt(f.image, 1, c0.center().x(), c0.center().y()), r.palette().indexed[1]);
        QCOMPARE(pixelAt(f.image, 1, cellRect(m, 0, 1).center().x(), c0.center().y()), r.palette().indexed[1]);
        QCOMPARE(pixelAt(f.image, 1, cellRect(m, 0, 2).center().x(), c0.center().y()), r.palette().background);
        QCOMPARE(pixelAt(f.image, 1, cellRect(m, 0, 3).center().x(), c0.center().y()), qRgb(10, 20, 30));
        QCOMPARE(pixelAt(f.image, 1, cellRect(m, 0, 5).center().x(), c0.center().y()), r.palette().indexed[12]);
        // Row 1 stays untouched.
        QCOMPARE(pixelAt(f.image, 1, c0.center().x(), cellRect(m, 1, 0).center().y()), r.palette().background);
    }

    void textUsesForegroundColor() {
        PainterRenderer r;
        r.setFont(testFont(14), 1.0);
        TerminalHarness h(10, 3);
        h.feedScript(R"(\e[38;2;255;0;0mW\e[0m W)");
        const Frame f = render(r, h.term(), 1.0);
        const CellMetrics& m = r.metrics();
        const QRgb bg = r.palette().background;
        QVERIFY(countNonBackground(f.image, 1, cellRect(m, 0, 0), bg) > 5);
        QCOMPARE(countNonBackground(f.image, 1, cellRect(m, 0, 1), bg), 0);  // blank cell
        bool sawRed = false;
        const QRectF a = cellRect(m, 0, 0);
        for (int y = int(a.top()); y < int(a.bottom()) && !sawRed; ++y) {
            for (int x = int(a.left()); x < int(a.right()); ++x) {
                sawRed = sawRed || f.image.pixel(x, y) == qRgb(255, 0, 0);
            }
        }
        QVERIFY(sawRed);
    }

    void asciiRunsStayAlignedWithTheCellGrid() {
        // 40 identical glyphs drawn as one run must end where the grid says.
        PainterRenderer r;
        r.setFont(testFont(13), 1.0);
        TerminalHarness h(60, 2);
        h.feed(std::string(40, 'M'));
        const Frame f = render(r, h.term(), 1.0);
        const CellMetrics& m = r.metrics();
        const QRgb bg = r.palette().background;
        QVERIFY(countNonBackground(f.image, 1, cellRect(m, 0, 39), bg) > 5);
        QCOMPARE(countNonBackground(f.image, 1, cellRect(m, 0, 41), bg), 0);
        // The last glyph's ink must stay inside its own cell and the next must be empty.
        QCOMPARE(countNonBackground(f.image, 1, QRectF(41 * m.cellWidth, 0, 19 * m.cellWidth, m.cellHeight), bg), 0);
    }

    void inverseSwapsColors() {
        PainterRenderer r;
        r.setFont(testFont(), 1.0);
        TerminalHarness h(10, 2);
        h.feedScript(R"(\e[7m \e[0m)");
        const Frame f = render(r, h.term(), 1.0);
        const QRectF c = cellRect(r.metrics(), 0, 0);
        QCOMPARE(pixelAt(f.image, 1, c.center().x(), c.center().y()), r.palette().foreground);
    }

    void hiddenTextIsNotDrawn() {
        PainterRenderer r;
        r.setFont(testFont(14), 1.0);
        TerminalHarness h(10, 2);
        h.feedScript(R"(\e[8mWWWW\e[0m)");
        const Frame f = render(r, h.term(), 1.0);
        QCOMPARE(countNonBackground(f.image, 1, cellRect(r.metrics(), 0, 0, 4), r.palette().background), 0);
    }

    void underlineAndStrikeAreDrawnOnBlankCells() {
        PainterRenderer r;
        r.setFont(testFont(), 1.0);
        TerminalHarness h(10, 2);
        h.feedScript(R"(\e[4m   \e[0m\e[9m   \e[0m)");
        const Frame f = render(r, h.term(), 1.0);
        const CellMetrics& m = r.metrics();
        const QRgb bg = r.palette().background;
        QVERIFY(countNonBackground(f.image, 1, cellRect(m, 0, 0, 3), bg) > 0);
        QVERIFY(countNonBackground(f.image, 1, cellRect(m, 0, 3, 3), bg) > 0);
        QCOMPARE(countNonBackground(f.image, 1, cellRect(m, 0, 6, 3), bg), 0);
    }

    void wideCharacterBackgroundCoversTwoCells() {
        PainterRenderer r;
        r.setFont(testFont(), 1.0);
        TerminalHarness h(10, 2);
        h.feedScript("\\e[42m\xE4\xB8\xAD\\e[0m");
        const Frame f = render(r, h.term(), 1.0);
        const CellMetrics& m = r.metrics();
        QCOMPARE(pixelAt(f.image, 1, cellRect(m, 0, 0).left() + 1, 1), r.palette().indexed[2]);
        QCOMPARE(pixelAt(f.image, 1, cellRect(m, 0, 1).right() - 1, 1), r.palette().indexed[2]);
        QCOMPARE(pixelAt(f.image, 1, cellRect(m, 0, 2).left() + 1, 1), r.palette().background);
    }

    void selectionIsHighlighted() {
        PainterRenderer r;
        r.setFont(testFont(), 1.0);
        TerminalHarness h(10, 3);
        h.feed("abcdef");
        Selection s;
        s.begin({h.term().screenTopLine(), 1}, SelectionMode::Character, h.term());
        s.extend({h.term().screenTopLine(), 3}, h.term());
        const Frame f = render(r, h.term(), 1.0, &s);
        const CellMetrics& m = r.metrics();
        const qreal y = m.cellHeight - 1;
        QCOMPARE(pixelAt(f.image, 1, cellRect(m, 0, 0).left() + 1, y), r.palette().background);
        QCOMPARE(pixelAt(f.image, 1, cellRect(m, 0, 1).left() + 1, y), r.palette().selectionBackground);
        QCOMPARE(pixelAt(f.image, 1, cellRect(m, 0, 3).left() + 1, y), r.palette().selectionBackground);
        QCOMPARE(pixelAt(f.image, 1, cellRect(m, 0, 4).left() + 1, y), r.palette().background);
    }

    void cursorShapes() {
        PainterRenderer r;
        r.setFont(testFont(), 1.0);
        TerminalHarness h(10, 3);
        const CellMetrics& m = r.metrics();
        const QRgb cursor = r.palette().cursor;
        const QRgb bg = r.palette().background;

        h.feedScript(R"(\e[1;3H\e[2 q)");  // steady block at column 2
        Frame f = render(r, h.term(), 1.0, nullptr, true, true);
        QCOMPARE(pixelAt(f.image, 1, cellRect(m, 0, 2).left() + 1, 1), cursor);
        QCOMPARE(pixelAt(f.image, 1, cellRect(m, 0, 2).right() - 1, m.cellHeight - 1), cursor);

        f = render(r, h.term(), 1.0, nullptr, true, false);  // unfocused: outline only
        QCOMPARE(pixelAt(f.image, 1, cellRect(m, 0, 2).left() + 0.5, 3), cursor);
        QCOMPARE(pixelAt(f.image, 1, cellRect(m, 0, 2).center().x(), cellRect(m, 0, 2).center().y()), bg);

        h.feedScript(R"(\e[4 q)");  // underline
        f = render(r, h.term(), 1.0, nullptr, true, true);
        QCOMPARE(pixelAt(f.image, 1, cellRect(m, 0, 2).center().x(), m.cellHeight - 1), cursor);
        QCOMPARE(pixelAt(f.image, 1, cellRect(m, 0, 2).center().x(), 2), bg);

        h.feedScript(R"(\e[6 q)");  // bar
        f = render(r, h.term(), 1.0, nullptr, true, true);
        QCOMPARE(pixelAt(f.image, 1, cellRect(m, 0, 2).left() + 0.5, m.cellHeight / 2), cursor);
        QCOMPARE(pixelAt(f.image, 1, cellRect(m, 0, 2).right() - 2, m.cellHeight / 2), bg);

        f = render(r, h.term(), 1.0, nullptr, false, true);  // cursor hidden for this frame
        QCOMPARE(pixelAt(f.image, 1, cellRect(m, 0, 2).left() + 0.5, m.cellHeight / 2), bg);
    }

    void onlyRowsInsideTheClipArePainted() {
        PainterRenderer r;
        r.setFont(testFont(), 1.0);
        TerminalHarness h(20, 8);
        h.feedScript(R"(\e[44m\e[2J)");
        const CellMetrics& m = r.metrics();

        // Paint everything, then repaint only row 3 into a sentinel-filled image.
        Frame full = render(r, h.term(), 1.0);
        QCOMPARE(r.lastPaintedRows(), 8);

        const QRectF rowClip = cellRect(m, 3, 0, 20);
        const Frame part = render(r, h.term(), 1.0, nullptr, false, true, INT64_MIN, rowClip);
        QCOMPARE(r.lastPaintedRows(), 1);
        QCOMPARE(pixelAt(part.image, 1, 5, cellRect(m, 3, 0).center().y()), r.palette().indexed[4]);
        QCOMPARE(pixelAt(part.image, 1, 5, cellRect(m, 2, 0).center().y()), kSentinel);  // untouched
        QCOMPARE(pixelAt(part.image, 1, 5, cellRect(m, 4, 0).center().y()), kSentinel);
        Q_UNUSED(full);
    }

    void changingOneLineRepaintsOneRow() {
        // The engine reports exactly which rows changed; those are all a view must repaint.
        TerminalHarness h(40, 12);
        h.term().clearDamage();
        h.feedScript(R"(\e[5;1Hupdated line)");
        int dirty = 0;
        for (int row = 0; row < 12; ++row) {
            dirty += h.term().rowDirty(row) ? 1 : 0;
        }
        QCOMPARE(dirty, 1);
    }

    void scrollbackRowsAreRendered() {
        PainterRenderer r;
        r.setFont(testFont(14), 1.0);
        TerminalHarness h(10, 3, 100);
        h.feedScript(R"(WWWW\r\n\r\n\r\n\r\n\r\n)");  // "WWWW" scrolls into history
        QVERIFY(h.term().scrollbackSize() > 0);
        const CellMetrics& m = r.metrics();
        const QRgb bg = r.palette().background;
        const Frame bottom = render(r, h.term(), 1.0);
        QCOMPARE(countNonBackground(bottom.image, 1, cellRect(m, 0, 0, 10), bg), 0);
        const Frame scrolled = render(r, h.term(), 1.0, nullptr, false, true, h.term().firstLine());
        QVERIFY(countNonBackground(scrolled.image, 1, cellRect(m, 0, 0, 4), bg) > 5);
    }

    void highDpiRenderingScalesTheImage() {
        PainterRenderer r;
        r.setFont(testFont(), 2.0);
        TerminalHarness h(10, 3);
        h.feedScript(R"(\e[41m \e[0m)");
        const Frame f = render(r, h.term(), 2.0);
        QCOMPARE(f.image.devicePixelRatio(), 2.0);
        const CellMetrics& m = r.metrics();
        QCOMPARE(m.devicePixelRatio, 2.0);
        QCOMPARE(f.image.width(), static_cast<int>(std::ceil(10 * m.cellWidth * 2)));
        // The first cell is fully red, device pixel by device pixel.
        for (int x = 0; x < static_cast<int>(m.cellWidth * 2); ++x) {
            QCOMPARE(f.image.pixel(x, 2), r.palette().indexed[1]);
        }
        QCOMPARE(f.image.pixel(static_cast<int>(m.cellWidth * 2) + 1, 2), r.palette().background);
    }

    void reverseVideoModeSwapsDefaults() {
        PainterRenderer r;
        r.setFont(testFont(), 1.0);
        TerminalHarness h(10, 2);
        h.feedScript(R"(\e[?5h)");
        const Frame f = render(r, h.term(), 1.0);
        // Default background cells render with the foreground color in reverse video.
        QCOMPARE(pixelAt(f.image, 1, 3, 3), r.palette().foreground);
    }

    void paletteResolvesAllColorKinds() {
        const TerminalPalette p = TerminalPalette::dark();
        QCOMPARE(p.resolve(kDefaultColor, true), p.foreground);
        QCOMPARE(p.resolve(kDefaultColor, false), p.background);
        QCOMPARE(p.resolve(indexedColor(1), true), p.indexed[1]);
        QCOMPARE(p.resolve(rgbColor(1, 2, 3), false), qRgb(1, 2, 3));
        // 6x6x6 cube corners and grayscale ramp
        QCOMPARE(p.indexed[16], qRgb(0, 0, 0));
        QCOMPARE(p.indexed[231], qRgb(255, 255, 255));
        QCOMPARE(p.indexed[196], qRgb(255, 0, 0));
        QCOMPARE(p.indexed[232], qRgb(8, 8, 8));
        QCOMPARE(p.indexed[255], qRgb(238, 238, 238));
    }
};

QTEST_MAIN(TestRenderer)
#include "test_renderer.moc"
