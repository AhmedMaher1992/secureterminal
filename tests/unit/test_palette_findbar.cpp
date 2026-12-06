// Command palette (filtering, enabled actions only, invocation) and the terminal find bar (open, next/previous,
// options, Escape returns focus to the terminal). Offscreen widgets driven with simulated keys.
#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QLineEdit>
#include <QListWidget>
#include <QSignalSpy>
#include <QtTest>

#include "terminal/LoopbackTransport.h"
#include "terminal/TerminalSession.h"
#include "ui/CommandPalette.h"
#include "ui/ShortcutRegistry.h"
#include "ui/terminal/TerminalView.h"

using namespace st::ui;

class TestPaletteFindBar : public QObject {
    Q_OBJECT

    // A view over a session with known content: 300 lines of history plus a screen of 10 rows.
    struct ViewRig {
        st::terminal::TerminalSession session{st::term::TerminalConfig{60, 10, 1000}};
        st::terminal::LoopbackTransport loop;
        TerminalView view;
        ViewRig() {
            session.attachTransport(&loop);
            loop.open();
            view.setSession(&session);
            view.resize(700, 260);
            view.show();
        }
        ~ViewRig() {
            view.setSession(nullptr);
        }
        [[nodiscard]] std::int64_t lineOf(const TerminalSearchMatch& m) const { return m.start.line; }
        [[nodiscard]] std::string text(std::int64_t line) const {
            std::string out;
            const auto& t = session.terminal();
            std::vector<st::term::Cell> scratch;
            bool wrapped = false;
            for (const auto& c : t.line(line, scratch, wrapped)) {
                if (!c.isContinuation()) st::term::appendCellText(out, c, t.clusters());
            }
            while (!out.empty() && out.back() == ' ') out.pop_back();
            return out;
        }
        bool waitForMatch(int ms = 5000) {
            QElapsedTimer t;
            t.start();
            while (t.elapsed() < ms) {
                QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
                if (!view.searchInProgress() && view.currentSearchMatch()) return true;
            }
            return false;
        }
        bool waitIdle(int ms = 5000) {
            QElapsedTimer t;
            t.start();
            while (t.elapsed() < ms && view.searchInProgress()) QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            return !view.searchInProgress();
        }
    };

private slots:
    void initTestCase() { setActiveShortcuts(ShortcutMap()); }

    // ------------------------------------------------------------------------------------------ palette
    void paletteListsOnlyEnabledActionsSorted() {
        QAction newTab("New Tab"), closePane("Close Pane"), reconnect("Reconnect"), copy("Copy\tCtrl+Shift+C");
        closePane.setEnabled(false);
        CommandPalette palette({&reconnect, &newTab, &closePane, &copy});
        QCOMPARE(palette.visibleCommands(), (QStringList{"Copy", "New Tab", "Reconnect"}));
        QCOMPARE(palette.currentCommand(), QString("Copy"));
    }

    void paletteFiltersCaseInsensitivelyByAllWords() {
        QAction a("New Tab"), b("Close Tab"), c("Split Horizontally (new pane below)"), d("Quick Connect...");
        CommandPalette palette({&a, &b, &c, &d});
        palette.setQuery("TAB");
        QCOMPARE(palette.visibleCommands(), (QStringList{"Close Tab", "New Tab"}));
        palette.setQuery("tab close");
        QCOMPARE(palette.visibleCommands(), QStringList{"Close Tab"});
        palette.setQuery("pane new");
        QCOMPARE(palette.visibleCommands(), QStringList{"Split Horizontally (new pane below)"});
        palette.setQuery("no such command");
        QVERIFY(palette.visibleCommands().isEmpty());
        QVERIFY(palette.currentCommand().isEmpty());
        QVERIFY(!palette.invokeCurrent());
    }

    void paletteInvokesWithEnterAndArrowKeys() {
        QAction a("Alpha"), b("Beta"), c("Gamma");
        QSignalSpy alpha(&a, &QAction::triggered), beta(&b, &QAction::triggered);
        CommandPalette palette({&a, &b, &c});
        palette.show();
        QVERIFY(QTest::qWaitForWindowExposed(&palette));
        QTest::keyClick(palette.queryEdit(), Qt::Key_Down);
        QCOMPARE(palette.currentCommand(), QString("Beta"));
        QTest::keyClick(palette.queryEdit(), Qt::Key_Return);
        QCOMPARE(beta.count(), 1);
        QCOMPARE(alpha.count(), 0);
        QCOMPARE(palette.result(), int(QDialog::Accepted));
        QVERIFY(!palette.isVisible());
    }

    void paletteDoesNotTriggerAnActionDisabledMeanwhile() {
        QAction a("Reconnect");
        QSignalSpy spy(&a, &QAction::triggered);
        CommandPalette palette({&a});
        a.setEnabled(false);  // e.g. the session ended while the palette was open
        QVERIFY(!palette.invokeCurrent());
        QCOMPARE(spy.count(), 0);
    }

    void paletteTypedQueryThenEnterTriggersTheFirstMatch() {
        QAction a("Start Terminal Logging..."), b("Stop Terminal Logging");
        b.setEnabled(false);
        QSignalSpy started(&a, &QAction::triggered);
        CommandPalette palette({&a, &b});
        palette.show();
        QVERIFY(QTest::qWaitForWindowExposed(&palette));
        QTest::keyClicks(palette.queryEdit(), "logg");
        QCOMPARE(palette.visibleCommands(), QStringList{"Start Terminal Logging..."});
        QTest::keyClick(palette.queryEdit(), Qt::Key_Return);
        QCOMPARE(started.count(), 1);
    }

    // ------------------------------------------------------------------------------------------ find bar
    void findBarOpensWithCtrlFAndFocusesTheQuery() {
        ViewRig rig;
        QVERIFY(QTest::qWaitForWindowExposed(&rig.view));
        rig.view.setFocus();
        QTRY_VERIFY(rig.view.hasFocus());
        QVERIFY(!rig.view.isSearchOpen());
        QTest::keyClick(&rig.view, Qt::Key_F, Qt::ControlModifier);
        QTRY_VERIFY(rig.view.isSearchOpen());
        QTRY_VERIFY(rig.view.searchEdit()->hasFocus());
    }

    void enterFindsNextAndShiftEnterFindsPrevious() {
        ViewRig rig;
        for (int i = 0; i < 300; ++i) {
            rig.session.feedNow(QByteArray(i % 100 == 0 ? "needle " : "hay ") + QByteArray::number(i) + "\r\n");
        }
        rig.view.openSearch();
        QTest::keyClicks(rig.view.searchEdit(), "needle");
        QVERIFY(rig.waitForMatch());
        const auto first = rig.view.currentSearchMatch()->start.line;
        QVERIFY2(rig.text(first).rfind("needle ", 0) == 0, rig.text(first).c_str());

        QTest::keyClick(rig.view.searchEdit(), Qt::Key_Return);  // next
        QVERIFY(rig.waitForMatch());
        const auto second = rig.view.currentSearchMatch()->start.line;
        QVERIFY(second != first);
        QVERIFY(rig.text(second).rfind("needle ", 0) == 0);

        rig.view.findPrevious();  // the up arrow
        QVERIFY(rig.waitForMatch());
        QCOMPARE(rig.view.currentSearchMatch()->start.line, first);
        rig.view.findNext();  // the down arrow
        QVERIFY(rig.waitForMatch());
        QCOMPARE(rig.view.currentSearchMatch()->start.line, second);
    }

    void caseWholeWordAndScopeOptionsChangeTheResult() {
        ViewRig rig;
        rig.session.feedNow("Needles in history\r\n");
        for (int i = 0; i < 50; ++i) rig.session.feedNow("filler\r\n");
        rig.session.feedNow("a needle on screen\r\n");
        rig.view.openSearch();

        rig.view.searchEdit()->setText("Needle");
        QVERIFY(rig.waitForMatch());  // case-insensitive: either line matches
        rig.view.searchCaseOption()->setChecked(true);
        QVERIFY(rig.waitForMatch());
        QVERIFY2(rig.text(rig.view.currentSearchMatch()->start.line) == "Needles in history", "case-sensitive match");

        rig.view.searchCaseOption()->setChecked(false);
        rig.view.searchWholeWordOption()->setChecked(true);  // "Needles" is no longer a match
        QVERIFY(rig.waitForMatch());
        QCOMPARE(QString::fromStdString(rig.text(rig.view.currentSearchMatch()->start.line)), QString("a needle on screen"));

        rig.view.searchWholeWordOption()->setChecked(false);
        rig.view.searchEdit()->setText("Needles");
        QVERIFY(rig.waitForMatch());  // found in scrollback
        rig.view.scrollToBottom();  // finding the history match scrolled the view to it; "visible" means what is shown
        rig.view.searchScopeOption()->setCurrentIndex(rig.view.searchScopeOption()->findData(true));  // visible screen only
        QVERIFY(rig.waitIdle());
        QVERIFY2(!rig.view.currentSearchMatch(), "the history line is outside the visible screen");
    }

    void escapeClosesTheBarAndReturnsFocusToTheTerminal() {
        ViewRig rig;
        QVERIFY(QTest::qWaitForWindowExposed(&rig.view));
        rig.session.feedNow("needle\r\n");
        rig.view.setFocus();
        QTest::keyClick(&rig.view, Qt::Key_F, Qt::ControlModifier);
        QTRY_VERIFY(rig.view.searchEdit()->hasFocus());
        QTest::keyClicks(rig.view.searchEdit(), "needle");
        QVERIFY(rig.waitForMatch());
        QTest::keyClick(rig.view.searchEdit(), Qt::Key_Escape);
        QTRY_VERIFY(!rig.view.isSearchOpen());
        QTRY_VERIFY(rig.view.hasFocus());
        QVERIFY(!rig.view.currentSearchMatch());  // highlight removed
        // Typing goes to the terminal again (the loopback echoes it).
        const int col = rig.session.terminal().cursor().col;
        QTest::keyClicks(&rig.view, "zz");
        QTRY_VERIFY(rig.session.terminal().cursor().col > col);
    }
};

QTEST_MAIN(TestPaletteFindBar)
#include "test_palette_findbar.moc"
