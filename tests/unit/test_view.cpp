#include <QAccessible>
#include <QClipboard>
#include <QApplication>
#include <QMessageBox>
#include <QTimer>
#include <QGuiApplication>
#include <QScrollBar>
#include <QSignalSpy>
#include <QtTest>

#include "terminal/LoopbackTransport.h"
#include "terminal/TerminalSession.h"
#include "ui/terminal/TerminalView.h"

using namespace st::terminal;
using namespace st::term;
using namespace st::ui;

namespace {

std::string rowText(const Terminal& t, int row) {
    std::string out;
    for (const Cell& c : t.screen().row(row).cells) {
        if (!c.isContinuation()) {
            appendCellText(out, c, t.clusters());
        }
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out;
}

// A view, its session and an echo transport, as the main window wires them.
struct Fixture {
    TerminalSession session{TerminalConfig{80, 24, 10000}};
    LoopbackTransport transport;
    TerminalView view;

    Fixture() {
        view.setSession(&session);
        session.attachTransport(&transport);
        transport.open();
        view.resize(820, 500);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        view.setFocus();
    }

    QPoint cellCenter(int row, int col) const {
        const CellMetrics& m = const_cast<TerminalView&>(view).renderer().metrics();
        // The grid starts after the view's padding (Phase 12).
        return QPoint(view.padding() + static_cast<int>((col + 0.5) * m.cellWidth), view.padding() + static_cast<int>((row + 0.5) * m.cellHeight));
    }
};

}  // namespace

class TestView : public QObject {
    Q_OBJECT
private slots:
    // Phase 13 (part 3.1): assistive technology reads the terminal through QAccessible's text interface (UI Automation's
    // Text pattern on Windows): a name, an editable-text role, the rows on screen and the cursor position.
    void screenTextIsAccessible() {
        Fixture f;
        f.session.feedNow("hello world\r\nsecond line");
        QAccessibleInterface* iface = QAccessible::queryAccessibleInterface(&f.view);
        QVERIFY(iface != nullptr);
        QCOMPARE(iface->role(), QAccessible::EditableText);
        QCOMPARE(iface->text(QAccessible::Name), QStringLiteral("Terminal"));
        QAccessibleTextInterface* text = iface->textInterface();
        QVERIFY2(text != nullptr, "the terminal exposes no text");
        const QString all = text->text(0, text->characterCount());
        QVERIFY(all.startsWith(QStringLiteral("hello world\nsecond line")));
        QCOMPARE(text->cursorPosition(), static_cast<int>(QStringLiteral("hello world\nsecond line").size()));
        QVERIFY(iface->state().readOnly);
        // A character's rectangle is on the screen where it is drawn: "s" of "second" starts row 1, column 0.
        const QRect r = text->characterRect(12);
        QVERIFY(!r.isNull());
        QCOMPARE(text->offsetAtPoint(r.center()), 12);
    }

    void gridFollowsViewportSizeAndIsForwardedToTheTransport() {
        Fixture f;
        QVERIFY(f.view.columns() > 40 && f.view.rows() > 10);
        QCOMPARE(f.session.terminal().cols(), f.view.columns());
        QCOMPARE(f.session.terminal().rows(), f.view.rows());
        QCOMPARE(static_cast<int>(f.transport.size().columns), f.view.columns());

        const int before = f.view.columns();
        f.view.resize(420, 300);
        QTRY_VERIFY(f.view.columns() < before);
        QCOMPARE(f.session.terminal().cols(), f.view.columns());
        QCOMPARE(static_cast<int>(f.transport.size().rows), f.view.rows());
    }

    void typingReachesTheTransportAndIsEchoed() {
        Fixture f;
        QTest::keyClicks(&f.view, "hello");
        QTRY_COMPARE(rowText(f.session.terminal(), 0), std::string("hello"));
        QTest::keyClick(&f.view, Qt::Key_Return);
        QTest::keyClick(&f.view, Qt::Key_Up);
        QTRY_COMPARE(rowText(f.session.terminal(), 1), std::string("^[[A"));
    }

    void controlAndApplicationCursorKeys() {
        Fixture f;
        QSignalSpy out(&f.session, &TerminalSession::outputReady);
        QTest::keyClick(&f.view, Qt::Key_C, Qt::ControlModifier);
        QCOMPARE(out.takeLast().at(0).toByteArray(), QByteArray("\x03"));
        f.session.feedNow("\x1b[?1h");
        QTest::keyClick(&f.view, Qt::Key_Left);
        QCOMPARE(out.takeLast().at(0).toByteArray(), QByteArray("\x1bOD"));
        QTest::keyClick(&f.view, Qt::Key_F5);
        QCOMPARE(out.takeLast().at(0).toByteArray(), QByteArray("\x1b[15~"));
        QTest::keyClick(&f.view, Qt::Key_Tab);  // Tab must reach the terminal, not move focus
        QCOMPARE(out.takeLast().at(0).toByteArray(), QByteArray("\t"));
        QVERIFY(f.view.hasFocus());
    }

    void unicodeTextInput() {
        Fixture f;
        QSignalSpy out(&f.session, &TerminalSession::outputReady);
        QKeyEvent press(QEvent::KeyPress, Qt::Key_unknown, Qt::NoModifier, QString::fromUtf8("中"));
        QCoreApplication::sendEvent(&f.view, &press);
        QCOMPARE(out.takeLast().at(0).toByteArray(), QByteArray("\xE4\xB8\xAD"));
    }

    void mouseDragSelectsText() {
        Fixture f;
        f.session.feedNow("hello world\r\nsecond line");
        QTest::mousePress(f.view.viewport(), Qt::LeftButton, {}, f.cellCenter(0, 0));
        QTest::mouseMove(f.view.viewport(), f.cellCenter(0, 4));
        QTest::mouseRelease(f.view.viewport(), Qt::LeftButton, {}, f.cellCenter(0, 4));
        QCOMPARE(f.session.selectedText(), QString("hello"));

        f.view.copySelection();
        QCOMPARE(QGuiApplication::clipboard()->text(), QString("hello"));

        // A plain click clears the selection.
        QTest::mouseClick(f.view.viewport(), Qt::LeftButton, {}, f.cellCenter(1, 3));
        QVERIFY(!f.session.selection().active());
    }

    void doubleClickSelectsAWord() {
        Fixture f;
        f.session.feedNow("hello world");
        QTest::mouseDClick(f.view.viewport(), Qt::LeftButton, {}, f.cellCenter(0, 8));
        QCOMPARE(f.session.selectedText(), QString("world"));
    }

    void shiftClickExtendsAndAltDragIsRectangular() {
        Fixture f;
        f.session.feedNow("abcdef\r\nghijkl\r\nmnopqr");
        QTest::mousePress(f.view.viewport(), Qt::LeftButton, Qt::AltModifier, f.cellCenter(0, 1));
        QTest::mouseMove(f.view.viewport(), f.cellCenter(2, 3));
        QTest::mouseRelease(f.view.viewport(), Qt::LeftButton, Qt::AltModifier, f.cellCenter(2, 3));
        QCOMPARE(f.session.selectedText(), QString("bcd\nhij\nnop"));
    }

    void copyOnSelect() {
        Fixture f;
        f.view.setCopyOnSelect(true);
        QGuiApplication::clipboard()->setText("before");
        f.session.feedNow("copy me");
        QTest::mousePress(f.view.viewport(), Qt::LeftButton, {}, f.cellCenter(0, 0));
        QTest::mouseMove(f.view.viewport(), f.cellCenter(0, 3));
        QTest::mouseRelease(f.view.viewport(), Qt::LeftButton, {}, f.cellCenter(0, 3));
        QCOMPARE(QGuiApplication::clipboard()->text(), QString("copy"));
    }

    void pasteUsesBracketedModeWhenRequested() {
        Fixture f;
        const auto acceptPasteConfirmation = [] {
            QTimer::singleShot(0, [] {
                if (auto* dialog = qobject_cast<QMessageBox*>(QApplication::activeModalWidget())) {
                    dialog->done(QMessageBox::Yes);
                }
            });
        };
        QSignalSpy out(&f.session, &TerminalSession::outputReady);
        QGuiApplication::clipboard()->setText("one\ntwo");
        acceptPasteConfirmation();
        f.view.paste();
        QCOMPARE(out.takeLast().at(0).toByteArray(), QByteArray("one\rtwo"));
        f.session.feedNow("\x1b[?2004h");
        acceptPasteConfirmation();
        f.view.paste();
        QCOMPARE(out.takeLast().at(0).toByteArray(), QByteArray("\x1b[200~one\rtwo\x1b[201~"));
    }

    void mouseReportingReplacesSelectionUnlessShiftIsHeld() {
        Fixture f;
        f.session.feedNow("\x1b[?1000h\x1b[?1006h");
        QSignalSpy out(&f.session, &TerminalSession::outputReady);
        QTest::mouseClick(f.view.viewport(), Qt::LeftButton, {}, f.cellCenter(3, 2));
        QCOMPARE(out.count(), 2);
        QCOMPARE(out.at(0).at(0).toByteArray(), QByteArray("\x1b[<0;3;4M"));
        QCOMPARE(out.at(1).at(0).toByteArray(), QByteArray("\x1b[<0;3;4m"));
        QVERIFY(!f.session.selection().active());

        out.clear();
        QTest::mousePress(f.view.viewport(), Qt::LeftButton, Qt::ShiftModifier, f.cellCenter(0, 0));
        QVERIFY(out.isEmpty());  // Shift bypasses reporting
        QVERIFY(f.session.selection().active());
    }

    void wheelScrollsHistoryOrIsReported() {
        Fixture f;
        for (int i = 0; i < 100; ++i) {
            f.session.feedNow("line " + QByteArray::number(i) + "\r\n");
        }
        QVERIFY(f.view.verticalScrollBar()->maximum() > 50);
        QCOMPARE(f.view.scrollOffset(), 0);

        QWheelEvent up(QPointF(50, 50), QPointF(50, 50), QPoint(), QPoint(0, 120), Qt::NoButton, Qt::NoModifier,
                       Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(f.view.viewport(), &up);
        QCOMPARE(f.view.scrollOffset(), 3);
        QWheelEvent down(QPointF(50, 50), QPointF(50, 50), QPoint(), QPoint(0, -120), Qt::NoButton, Qt::NoModifier,
                         Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(f.view.viewport(), &down);
        QCOMPARE(f.view.scrollOffset(), 0);

        // With mouse tracking on, the wheel goes to the application instead.
        f.session.feedNow("\x1b[?1000h\x1b[?1006h");
        QSignalSpy out(&f.session, &TerminalSession::outputReady);
        QCoreApplication::sendEvent(f.view.viewport(), &up);
        QCOMPARE(f.view.scrollOffset(), 0);
        QCOMPARE(out.count(), 1);
        QVERIFY(out.at(0).at(0).toByteArray().startsWith("\x1b[<64;"));
    }

    void readingHistoryStaysPutWhileOutputArrives() {
        Fixture f;
        for (int i = 0; i < 200; ++i) {
            f.session.feedNow("line " + QByteArray::number(i) + "\r\n");
        }
        f.view.scrollLines(10);
        const int offset = f.view.scrollOffset();
        QCOMPARE(offset, 10);
        const std::int64_t topBefore = f.session.terminal().screenTopLine() - offset;
        for (int i = 0; i < 25; ++i) {
            f.session.feedNow("more " + QByteArray::number(i) + "\r\n");
        }
        // The same lines remain visible: the offset grew by the number of lines that scrolled in.
        QCOMPARE(f.session.terminal().screenTopLine() - f.view.scrollOffset(), topBefore);
        QCOMPARE(f.view.scrollOffset(), offset + 25);

        QTest::keyClick(&f.view, Qt::Key_A);  // typing snaps back to the bottom
        QCOMPARE(f.view.scrollOffset(), 0);
    }

    void shiftPageKeysScrollHistory() {
        Fixture f;
        for (int i = 0; i < 100; ++i) {
            f.session.feedNow("x\r\n");
        }
        QTest::keyClick(&f.view, Qt::Key_PageUp, Qt::ShiftModifier);
        QCOMPARE(f.view.scrollOffset(), f.view.rows() - 1);
        QTest::keyClick(&f.view, Qt::Key_End, Qt::ShiftModifier);
        QCOMPARE(f.view.scrollOffset(), 0);
    }

    void alternateScreenHasNoScrollback() {
        Fixture f;
        for (int i = 0; i < 100; ++i) {
            f.session.feedNow("x\r\n");
        }
        f.view.scrollLines(20);
        f.session.feedNow("\x1b[?1049h");
        QCOMPARE(f.view.scrollOffset(), 0);
        QCOMPARE(f.view.verticalScrollBar()->maximum(), 0);
        f.session.feedNow("\x1b[?1049l");
        QVERIFY(f.view.verticalScrollBar()->maximum() > 0);
    }

    void zoomChangesTheCellGrid() {
        Fixture f;
        const int cols = f.view.columns();
        QTest::keyClick(&f.view, Qt::Key_Plus, Qt::ControlModifier);
        QTest::keyClick(&f.view, Qt::Key_Plus, Qt::ControlModifier);
        QVERIFY(f.view.columns() < cols);
        QCOMPARE(f.session.terminal().cols(), f.view.columns());
        QTest::keyClick(&f.view, Qt::Key_0, Qt::ControlModifier);
        QCOMPARE(f.view.columns(), cols);
    }

    void outputRepaintsTheViewport() {
        Fixture f;
        QTest::qWait(50);
        const qint64 before = f.view.paintedFrames();
        f.session.feedNow("repaint me");
        QTRY_VERIFY(f.view.paintedFrames() > before);
    }
};

QTEST_MAIN(TestView)
#include "test_view.moc"
