// Phase 12 part 2.4: what rc1 showed badly on a real display.
//   * tab titles: console programs set the full path of their executable; the tab shows the file name, the tooltip
//     the full title;
//   * dialogs larger than their screen are shrunk when shown (DialogRules);
//   * a first start: the Sessions panel explains what to do instead of being empty, the main tool bar offers the
//     first commands, and the button bar's "+" says what it adds;
//   * terminal text keeps a configurable padding from the pane's edges (Options > Terminal padding), and mouse
//     positions map to the right cells with it;
//   * the terminal's scroll bar takes the terminal's colours instead of a light platform strip.
#include <QComboBox>
#include <QDialog>
#include <QPushButton>
#include <QLabel>
#include <QScreen>
#include <QVBoxLayout>
#include <QMenu>
#include <QMenuBar>
#include <QRegularExpression>
#include <QScrollBar>
#include <QTabWidget>
#include <QToolBar>
#include <QTreeView>
#include <QtTest>

#include "app/Settings.h"
#include "security/InMemoryCredentialStore.h"
#include "sessions/SessionManager.h"
#include "terminal/LoopbackTransport.h"
#include "terminal/TerminalSession.h"
#include "ui/ButtonBar.h"
#include "ui/DialogRules.h"
#include "ui/MainWindow.h"
#include "ui/Preferences.h"
#include "ui/SessionBrowser.h"
#include "ui/WorkspaceController.h"
#include "ui/ActiveTerminal.h"
#include "ui/WorkspaceView.h"
#include "ui/terminal/TerminalPalette.h"
#include "ui/terminal/TerminalView.h"

using namespace st::ui;

namespace {

QString clean(QString t) {
    const qsizetype tab = t.indexOf(QLatin1Char('\t'));
    if (tab >= 0) t.truncate(tab);
    return t.remove(QLatin1Char('&')).trimmed();
}

bool menuPathExists(QMenuBar* bar, const QString& path) {
    const QStringList parts = path.split(QStringLiteral(" > "));
    QList<QAction*> level = bar->actions();
    for (int i = 0; i < parts.size(); ++i) {
        QAction* hit = nullptr;
        for (QAction* a : level) {
            if (!a->isSeparator() && a->isVisible() && clean(a->text()) == parts[i]) hit = a;
        }
        if (hit == nullptr) return false;
        if (i + 1 < parts.size()) {
            if (hit->menu() == nullptr) return false;
            level = hit->menu()->actions();
        }
    }
    return true;
}

}  // namespace

// Phase 13: the visible text of a pane's terminal.
QString paneText(MainWindow& w, st::workspace::PaneId pane) {
    const auto* t = w.controller().terminal(pane);
    if (t == nullptr) return {};
    const st::term::Terminal& term = t->session()->terminal();
    std::string out;
    for (int r = 0; r < term.rows(); ++r) {
        for (const st::term::Cell& c : term.screen().row(r).cells) {
            if (!c.isContinuation()) st::term::appendCellText(out, c, term.clusters());
        }
        // rows are joined without a separator: a wrapped message continues on the next row
    }
    return QString::fromStdString(out);
}

class FirstRunUiTest : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    int m_n = 0;

    std::unique_ptr<st::sessions::SessionManager> manager() {
        auto opened = st::sessions::SessionManager::open(std::filesystem::path(m_dir.path().toStdWString()) / (std::to_wstring(++m_n) + L".db"),
                                                         std::make_shared<st::security::InMemoryCredentialStore>());
        if (!opened.ok()) qFatal("db");
        return std::move(opened).value();
    }

private slots:
    void firstStartExplainsWhatToDo() {
        auto m = manager();
        st::app::Settings settings(m_dir.filePath(QStringLiteral("a.ini")));
        MainWindow w(settings);
        w.setSessionManager(m.get());
        w.show();
        QVERIFY(QTest::qWaitForWindowExposed(&w));
        SessionBrowser* browser = w.sessionBrowser();
        QVERIFY(browser != nullptr);
        QTRY_VERIFY(browser->emptyHint()->isVisible());
        QVERIFY(!browser->view()->isVisible());
        // Every menu path the hint names exists.
        const QRegularExpression bold(QStringLiteral("<b>([^<]+)</b>"));
        int paths = 0;
        for (auto it = bold.globalMatch(browser->emptyHint()->text()); it.hasNext();) {
            QString span = it.next().captured(1);
            span.replace(QStringLiteral("&gt;"), QStringLiteral(">"));
            if (!span.contains(QStringLiteral(" > "))) continue;
            ++paths;
            QVERIFY2(menuPathExists(w.menuBar(), span), qPrintable(span));
        }
        QCOMPARE(paths, 3);
        // The button bar's "+" says what it adds while there are no buttons.
        QAction* plus = nullptr;
        for (QAction* a : w.buttonBar()->actions()) {
            if (a->text().startsWith(QLatin1Char('+'))) plus = a;
        }
        QVERIFY(plus != nullptr);
        QCOMPARE(plus->text(), QStringLiteral("+ Add Button"));
        // The main tool bar.
        QToolBar* bar = w.mainToolBar();
        QVERIFY(bar != nullptr && bar->isVisible());
        QStringList texts;
        for (QAction* a : bar->actions()) {
            if (!a->isSeparator()) texts << a->text();
        }
        QCOMPARE(texts, (QStringList{"New Tab", "Quick Connect", "SFTP", "Split Right", "Split Down", "Find"}));
        // A saved session replaces the hint with the tree.
        st::sessions::SavedSession s;
        s.name = "first";
        s.protocol = st::sessions::Protocol::LocalShell;
        QVERIFY(m->createSession(s).ok());
        QTRY_VERIFY(browser->view()->isVisible());
        QVERIFY(!browser->emptyHint()->isVisible());
        st::sessions::MacroButton b;
        b.label = "uptime";
        b.sendText = "uptime";
        QVERIFY(m->createButton(b).ok());
        QTRY_COMPARE(plus->text(), QStringLiteral("+"));
    }

    void toolBarButtonsFollowTheirMenuCommands() {
        auto m = manager();
        st::app::Settings settings(m_dir.filePath(QStringLiteral("b.ini")));
        MainWindow w(settings);
        w.setSessionManager(m.get());
        w.show();
        QVERIFY(QTest::qWaitForWindowExposed(&w));
        QAction* split = nullptr;
        for (QAction* a : w.mainToolBar()->actions()) {
            if (a->text() == QStringLiteral("Split Right")) split = a;
        }
        QVERIFY(split != nullptr);
        QCOMPARE(split->isEnabled(), w.action(ActionId::SplitVertical)->isEnabled());
        QVERIFY(split->toolTip().contains(QStringLiteral("Split Vertically")));
        w.openLoopbackDemo();
        w.updateActions();
        QTRY_COMPARE(split->isEnabled(), w.action(ActionId::SplitVertical)->isEnabled());
        const int panes = static_cast<int>(w.controller().workspace().paneOrder(w.controller().workspace().activeTabId()).size());
        split->trigger();
        QTRY_COMPARE(static_cast<int>(w.controller().workspace().paneOrder(w.controller().workspace().activeTabId()).size()), panes + 1);
    }

    void tabsShowTheProgramNameAndTheFullTitleInTheTooltip() {
        auto m = manager();
        st::app::Settings settings(m_dir.filePath(QStringLiteral("c.ini")));
        MainWindow w(settings);
        w.setSessionManager(m.get());
        w.show();
        QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.openLoopbackDemo();
        st::terminal::TerminalSession* session = w.currentSession();
        QVERIFY(session != nullptr);
        session->feedNow("\x1b]0;C:\\WINDOWS\\system32\\cmd.exe - ping localhost\x07");
        QTabWidget* tabs = w.workspaceView()->tabWidget();
        const int i = tabs->currentIndex();
        QTRY_COMPARE(tabs->tabText(i), QStringLiteral("cmd - ping localhost"));
        QVERIFY(tabs->tabToolTip(i).startsWith(QStringLiteral("C:\\WINDOWS\\system32\\cmd.exe - ping localhost")));
        session->feedNow("\x1b]0;R&D build\x07");
        QTRY_COMPARE(tabs->tabText(i), QStringLiteral("R&&D build"));  // shown as "R&D build", not as a mnemonic
    }

    void paddingKeepsTextOffTheEdgeAndClicksHitTheRightCell() {
        st::terminal::LoopbackTransport transport;
        st::terminal::TerminalSession session;
        TerminalView view;
        view.setSession(&session);
        session.attachTransport(&transport);
        transport.open();
        view.resize(600, 300);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        QCOMPARE(view.padding(), Preferences::kDefaultTerminalPadding);
        const int colsWithDefault = view.columns();
        session.feedNow("\x1b[7mXXXXXXXXXX\x1b[0m\r\n");  // reverse video: the cells are filled with the text colour
        QTest::qWait(50);
        const QImage img = view.viewport()->grab().toImage();
        const qreal dpr = img.devicePixelRatio();
        const QRgb bg = view.renderer().palette().background & 0xFFFFFF;
        const auto pixel = [&](int x, int y) { return img.pixel(static_cast<int>(x * dpr), static_cast<int>(y * dpr)) & 0xFFFFFF; };
        const int ch = static_cast<int>(view.renderer().metrics().cellHeight);
        for (int y = 0; y < ch; ++y) {
            for (int x = 0; x < view.padding(); ++x) QCOMPARE(pixel(x, y), bg);  // the padding stays background
        }
        QVERIFY(pixel(view.padding() + 1, view.padding() + ch / 2) != bg);  // the first cell starts after it
        // Wider padding: fewer columns; zero: at least as many as with the default.
        view.setPadding(20);
        QTRY_VERIFY(view.columns() < colsWithDefault);
        view.setPadding(0);
        QTRY_VERIFY(view.columns() >= colsWithDefault);
        view.setPadding(12);
        // A click in the middle of cell (0, 3) selects from that cell.
        const auto& m = view.renderer().metrics();
        const QPoint c3(12 + static_cast<int>(3.5 * m.cellWidth), 12 + static_cast<int>(0.5 * m.cellHeight));
        const QPoint c6(12 + static_cast<int>(6.5 * m.cellWidth), 12 + static_cast<int>(0.5 * m.cellHeight));
        QTest::mousePress(view.viewport(), Qt::LeftButton, {}, c3);
        QTest::mouseMove(view.viewport(), c6);
        QTest::mouseRelease(view.viewport(), Qt::LeftButton, {}, c6);
        QCOMPARE(session.selectedText(), QStringLiteral("XXXX"));
    }

    void paddingFollowsTheOptions() {
        TerminalView view;
        Preferences::instance().setTerminalPadding(9);
        QCOMPARE(view.padding(), 9);
        Preferences::instance().setTerminalPadding(Preferences::kDefaultTerminalPadding);
        QCOMPARE(view.padding(), Preferences::kDefaultTerminalPadding);
        view.setPadding(2);  // an explicit value wins
        Preferences::instance().setTerminalPadding(7);
        QCOMPARE(view.padding(), 2);
        Preferences::instance().setTerminalPadding(Preferences::kDefaultTerminalPadding);
        // Settings: stored, read back, out-of-range values refused.
        st::app::Settings settings(m_dir.filePath(QStringLiteral("p.ini")));
        auto o = settings.uiOptions();
        QCOMPARE(o.terminalPadding, 4);
        o.terminalPadding = 16;
        settings.setUiOptions(o);
        QCOMPARE(settings.uiOptions().terminalPadding, 16);
        o.terminalPadding = 33;
        QVERIFY(!st::app::validate(o).isEmpty());
    }

    // Dialogs larger than their screen are shrunk when shown (Phase 12, DialogRules): to the screen area less the frame,
    // never below the minimum size.
    void dialogsLargerThanTheScreenAreShrunk() {
        const QSize frame(16, 39);
        QCOMPARE(fittedSize({600, 400}, {300, 200}, {1350, 700}, frame), QSize(600, 400));     // fits: unchanged
        QCOMPARE(fittedSize({900, 600}, {300, 200}, {910, 464}, frame), QSize(894, 425));      // 1366x768 at 150 %
        QCOMPARE(fittedSize({900, 600}, {300, 500}, {910, 464}, frame), QSize(894, 500));      // not below the minimum
        QDialog d;
        auto* l = new QVBoxLayout(&d);
        auto* tall = new QWidget(&d);
        tall->setMinimumSize(50, 50);
        l->addWidget(tall);
        const QRect area = d.screen()->availableGeometry();
        d.resize(area.width() + 300, area.height() + 300);
        fitToScreen(&d);
        QVERIFY(d.width() <= area.width() - frame.width());
        QVERIFY(d.height() <= area.height() - frame.height());
        QVERIFY(d.x() >= area.left() && d.y() >= area.top());
    }

    void scrollBarTakesTheTerminalColours() {
        TerminalView view;
        view.setPalette(TerminalPalette::dark());
        const QString dark = view.verticalScrollBar()->styleSheet();
        QVERIFY(dark.contains(QColor::fromRgba(TerminalPalette::dark().background).name()));
        view.setPalette(TerminalPalette::light());
        const QString light = view.verticalScrollBar()->styleSheet();
        QVERIFY(light.contains(QColor::fromRgba(TerminalPalette::light().background).name()));
        QVERIFY(dark != light);
    }

    // Phase 13 (rc2 review 2.1): a first tab whose shell cannot be started shows the error and offers the shells that
    // exist; picking one starts it in the same pane.
    void failedShellOffersOtherShells() {
        auto m = manager();
        st::app::Settings settings(m_dir.filePath(QStringLiteral("shell.ini")));
        MainWindow w(settings);
        w.setSessionManager(m.get());
        w.show();
        QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.openFirstLocalShell(QStringLiteral("C:\\does\\not\\exist\\shell.exe"));
        QCOMPARE(w.controller().workspace().tabs().size(), std::size_t{1});
        const auto frame = [&w]() -> st::ui::PaneFrame* {
            const auto frames = w.findChildren<st::ui::PaneFrame*>();
            return frames.size() == 1 ? frames.first() : nullptr;
        };
        QTRY_VERIFY(frame() != nullptr && frame()->shellBar()->isVisible());
        const st::workspace::PaneId pane = frame()->paneId();
        QCOMPARE(w.controller().workspace().pane(pane)->status, st::workspace::PaneStatus::Failed);
        QTRY_VERIFY2(paneText(w, pane).contains(QStringLiteral("not installed or could not be found")), qPrintable(paneText(w, pane).simplified()));
        QVERIFY(!paneText(w, pane).contains(QStringLiteral("echo hello")));
        const int cmd = frame()->shellChoice()->findData(QStringLiteral("cmd"));
        QVERIFY2(cmd >= 0, "cmd is not offered");
        frame()->shellChoice()->setCurrentIndex(cmd);
        frame()->shellStart()->click();
        QTRY_VERIFY_WITH_TIMEOUT(w.controller().workspace().pane(pane)->status != st::workspace::PaneStatus::Failed &&
                                     w.controller().workspace().pane(pane)->status != st::workspace::PaneStatus::Idle, 15000);
        QTRY_VERIFY(frame() != nullptr && !frame()->shellBar()->isVisible());
        QCOMPARE(QString::fromStdString(w.controller().workspace().pane(pane)->localSpec), QStringLiteral("cmd"));
        w.close();
    }
};

QTEST_MAIN(FirstRunUiTest)
#include "test_first_run_ui.moc"
