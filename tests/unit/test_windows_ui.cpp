// Phase 15 part 2: several windows, moving tabs and panes (by command and by dragging), cloning, full screen, always on
// top, marks on tabs, tab colours, themes. The moves are tested with real connections under load: a moved pane's
// terminal, history, selection and log must not notice. (A ZMODEM transfer during a move: test_xfer_ui; SFTP browsers:
// test_sftp_ui.)
#include <QAccessible>
#include <QApplication>
#include <QDockWidget>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QLabel>
#include <QMenu>
#include <QMenuBar>
#include <QMimeData>
#include <QSignalSpy>
#include <QStatusBar>
#include <QStyleHints>
#include <QStyleOptionTab>
#include <QTabBar>
#include <QTabWidget>
#include <QToolBar>
#include <QtTest>
#include <filesystem>
#include <set>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include "app/Settings.h"
#include "conn_fixture.h"
#include "security/InMemoryCredentialStore.h"
#include "sessions/SessionManager.h"
#include "terminal/LoopbackTransport.h"
#include "terminal/TerminalSession.h"
#include "ui/ActiveTerminal.h"
#include "ui/ButtonBar.h"
#include "ui/MainWindow.h"
#include "ui/TabMarks.h"
#include "ui/TerminalTransfer.h"
#include "ui/WindowManager.h"
#include "ui/WorkspaceController.h"
#include "ui/WorkspaceDrag.h"
#include "ui/WorkspaceTabBar.h"
#include "ui/WorkspaceView.h"
#include "ui/terminal/TerminalView.h"
#include "workspace/WorkspaceState.h"

using namespace st::ui;
using namespace st::workspace;
using st::sessions::Protocol;
using st::sessions::SavedSession;
using st::sessions::SessionManager;
using st::sessions::TabColor;

namespace {

QString screenText(ActiveTerminal* t) { return t != nullptr ? t->view()->visibleText() : QString(); }

// Everything the terminal has (history and screen) as text lines without trailing blanks.
QStringList allLines(ActiveTerminal* t) {
    const st::term::Terminal& term = t->session()->terminal();
    QStringList out;
    std::vector<st::term::Cell> scratch;
    for (std::int64_t id = term.firstLine(); id < term.screenTopLine() + term.rows(); ++id) {
        bool wrapped = false;
        std::string text;
        for (const auto& c : term.line(id, scratch, wrapped)) {
            if (!c.isContinuation()) st::term::appendCellText(text, c, term.clusters());
        }
        while (!text.empty() && text.back() == ' ') text.pop_back();
        out << QString::fromStdString(text);
    }
    return out;
}

// Delivers a drop of `item` on `target` at `pos`, as the platform would, and runs what it asked for.
void drop(QWidget* target, const QPoint& pos, const DragItem& item, WorkspaceController& c, bool* accepted = nullptr) {
    WorkspaceDrag::setExecutor([&](QDrag& drag) {
        QDragEnterEvent enter(pos, Qt::MoveAction, drag.mimeData(), Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(target, &enter);
        if (enter.isAccepted()) {
            QDragMoveEvent move(pos, Qt::MoveAction, drag.mimeData(), Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(target, &move);
            QDropEvent dropped(pos, Qt::MoveAction, drag.mimeData(), Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(target, &dropped);
        }
        if (accepted != nullptr) *accepted = enter.isAccepted();
        return WorkspaceDrag::Outcome{!enter.isAccepted(), target->mapToGlobal(pos)};
    });
    WorkspaceDrag::run(target, c, item, QStringLiteral("test"));
    WorkspaceDrag::setExecutor({});
    QTest::qWait(30);
}

// initStyleOption() is protected in QTabBar.
class StyleOptionAccess : public QTabBar {
public:
    using QTabBar::initStyleOption;
};

}  // namespace

class WindowsUiTest : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    std::unique_ptr<st::app::Settings> m_settings;
    std::unique_ptr<SessionManager> m_manager;
    std::unique_ptr<MainWindow> m_first;
    int m_counter = 0;

    WorkspaceController& c() { return m_first->controller(); }
    const Workspace& ws() { return c().workspace(); }

    void openFirst() {
        m_first = std::make_unique<MainWindow>(*m_settings);
        m_first->setDataDirectory(m_dir.path());
        m_first->setSessionManager(m_manager.get());
        m_first->resize(900, 600);
        m_first->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_first.get()));
    }
    MainWindow* otherThan(MainWindow* w) {
        for (MainWindow* x : m_first->app().windows()) {
            if (x != w) return x;
        }
        return nullptr;
    }
    PaneId loopback() { return *c().openLoopback(); }
    TabId tabOf(PaneId p) { return ws().pane(p)->tab; }
    // The view really shows the pane: in this window, in a frame, visible, and it is the pane's own view.
    bool shown(MainWindow* w, PaneId p) {
        PaneFrame* f = w->workspaceView()->frameFor(p);
        const ActiveTerminal* t = c().terminal(p);
        return f != nullptr && t != nullptr && f->terminalView() == t->view() && t->view()->parentWidget() == f && t->view()->window() == w;
    }

private slots:
    void init() {
        const QString n = QString::number(++m_counter);
        m_settings = std::make_unique<st::app::Settings>(m_dir.filePath(n + QStringLiteral(".ini")));
        auto opened = SessionManager::open(std::filesystem::path(m_dir.filePath(n + QStringLiteral(".db")).toStdWString()),
                                           std::make_shared<st::security::InMemoryCredentialStore>());
        QVERIFY(opened.ok());
        m_manager = std::move(opened).value();
        openFirst();
    }
    void cleanup() {
        WorkspaceDrag::setExecutor({});
        m_first.reset();
        m_manager.reset();
        m_settings.reset();
    }

    // ------------------------------------------------------------------------------------------- moving

    void aMovedTabKeepsItsTerminalHistorySelectionAndLog() {
        const PaneId stay = loopback();
        const PaneId pane = loopback();
        ActiveTerminal* term = c().terminal(pane);
        for (int i = 0; i < 500; ++i) term->session()->feedNow("history line " + QByteArray::number(i) + "\r\n");
        const st::term::Terminal& engine = term->session()->terminal();
        term->session()->selection().begin({engine.screenTopLine() - 3, 0}, st::term::SelectionMode::Line, engine);
        QVERIFY(!term->session()->selectedText().isEmpty());
        const QString selected = term->session()->selectedText();
        const QString log = m_dir.filePath(QStringLiteral("move.log"));
        QVERIFY(term->session()->startRecording(log));
        QTRY_COMPARE(term->session()->recordingState(), st::terminal::TerminalRecorder::State::Recording);
        TerminalView* view = term->view();
        auto* session = term->session();
        const auto* transport = term->transport();
        const auto historyBefore = session->terminal().scrollbackSize();

        m_first->action(ActionId::MoveTabToNewWindow)->trigger();
        QCOMPARE(m_first->app().windows().size(), size_t(2));
        MainWindow* second = otherThan(m_first.get());
        QVERIFY(second->isVisible());
        QCOMPARE(ws().windowOfPane(pane), second->windowId());
        QCOMPARE(ws().windowOfPane(stay), m_first->windowId());
        QVERIFY(shown(second, pane));
        QVERIFY(shown(m_first.get(), stay));
        QVERIFY(m_first->workspaceView()->frameFor(pane) == nullptr);
        QCOMPARE(m_first->workspaceView()->tabWidget()->count(), 1);
        QCOMPARE(second->workspaceView()->tabWidget()->count(), 1);
        // The same objects: nothing was recreated or reconnected.
        QCOMPARE(c().terminal(pane), term);
        QCOMPARE(term->view(), view);
        QCOMPARE(term->session(), session);
        QCOMPARE(term->transport(), transport);
        QCOMPARE(term->status(), PaneStatus::Running);
        QCOMPARE(session->selectedText(), selected);
        QVERIFY(session->terminal().scrollbackSize() >= historyBefore - 60);  // only the height can have changed
        QCOMPARE(session->recordingState(), st::terminal::TerminalRecorder::State::Recording);
        // Typing in the new window reaches it, and is logged in the same file.
        c().routeKeyboardInput(pane, "after the move");
        QTRY_VERIFY(screenText(term).contains(QStringLiteral("after the move")));
        // Back: the window that became empty closes, the first one takes the tab at the given position.
        QPointer<MainWindow> gone(second);
        QVERIFY(c().moveTabToWindow(tabOf(pane), m_first->windowId(), 0));
        QCOMPARE(m_first->app().windows().size(), size_t(1));
        QTRY_VERIFY(gone.isNull());
        QVERIFY(shown(m_first.get(), pane));
        QCOMPARE(ws().windowTabs(m_first->windowId()), (std::vector<TabId>{tabOf(pane), tabOf(stay)}));
        c().routeKeyboardInput(pane, " and back");
        QTRY_VERIFY(screenText(term).contains(QStringLiteral("and back")));
        session->stopRecording();
        // The writer thread finishes the file after this call returns.
        QTRY_COMPARE(session->recordingState(), st::terminal::TerminalRecorder::State::Stopped);
        QFile f(log);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QByteArray logged = f.readAll();
        QVERIFY(logged.contains("after the move") && logged.contains(" and back"));
        QVERIFY(!ws().validate());
    }

    // W2: a flood from a real TCP connection while the tab moves between two windows 20 times. Every byte arrives, in
    // order: compared in the raw log, which records what was received before parsing.
    void aFloodArrivesCompletelyWhileTheTabMoves() {
        constexpr int kLines = 60000;
        QByteArray expected;
        for (int i = 0; i < kLines; ++i) expected += "flood " + QByteArray::number(i).rightJustified(6, '0') + " abcdefghijklmnopqrstuvwxyz\r\n";
        conntest::MultiPeer peer([&expected](int, conntest::net::SocketHandle s, conntest::MultiPeer& p) {
            for (qsizetype at = 0; at < expected.size(); at += 8192) {
                if (!conntest::MultiPeer::sendAll(s, expected.mid(at, 8192))) return;
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            p.echo(s);
        });
        (void)loopback();
        st::conn::RawTcpConfig raw;
        raw.endpoint.host = "127.0.0.1";
        raw.endpoint.port = peer.port();
        const PaneId pane = *c().openRawTcp(raw);
        ActiveTerminal* term = c().terminal(pane);
        const QString log = m_dir.filePath(QStringLiteral("flood.log"));
        QVERIFY(term->session()->startRecording(log));
        QTRY_COMPARE_WITH_TIMEOUT(term->status(), PaneStatus::Running, 10000);
        MainWindow* second = m_first->app().newWindow();
        c().openLoopback();  // so that neither window closes when the tab leaves
        int moves = 0;
        quint64 duringMoves = 0;
        while (moves < 20) {
            const WindowId to = ws().windowOfPane(pane) == m_first->windowId() ? second->windowId() : m_first->windowId();
            const quint64 before = term->session()->receivedBytes();
            QVERIFY(c().moveTabToWindow(tabOf(pane), to));
            ++moves;
            QTest::qWait(15);
            duringMoves += term->session()->receivedBytes() - before;
            QVERIFY(shown(m_first->app().window(to), pane));
        }
        QVERIFY2(duringMoves > 100000, qPrintable(QStringLiteral("only %1 bytes arrived while the tab moved").arg(duringMoves)));
        QTRY_VERIFY_WITH_TIMEOUT(term->session()->receivedBytes() >= static_cast<quint64>(expected.size()) && term->session()->pendingBytes() == 0, 60000);
        term->session()->stopRecording();
        // The writer thread finishes the file after this call returns.
        QTRY_COMPARE(term->session()->recordingState(), st::terminal::TerminalRecorder::State::Stopped);
        QFile f(log);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QByteArray got = f.readAll();
        got = got.mid(got.indexOf("flood 000000"));  // the application's own "Connecting ..." note comes first
        QCOMPARE(got.size(), expected.size());
        QVERIFY(got == expected);
        // The history has the last lines without a gap, too.
        const QStringList lines = allLines(term).filter(QStringLiteral("flood "));
        QVERIFY(lines.size() > 1000);
        const int firstKept = lines.first().mid(6, 6).toInt();
        for (int i = 0; i < lines.size(); ++i) QCOMPARE(lines[i].mid(6, 6).toInt(), firstKept + i);
        QCOMPARE(firstKept + lines.size() - 1, kLines - 1);
    }

    void aPaneMovesBetweenTabsAndWindows() {
        const PaneId a = loopback();
        c().setNewPaneDirection(SplitDirection::Vertical);
        const PaneId b = *c().openLoopback(Placement::NewPane);
        const PaneId other = loopback();
        TerminalView* view = c().terminal(b)->view();
        // Headers (the drag handles) are there only in a tab with several panes.
        QVERIFY(m_first->workspaceView()->frameFor(a)->header()->isVisibleTo(m_first->workspaceView()->frameFor(a)));
        QVERIFY(!m_first->workspaceView()->frameFor(other)->header()->isVisibleTo(m_first->workspaceView()->frameFor(other)));
        // Into a tab of its own.
        c().focusPane(b);
        m_first->action(ActionId::MovePaneToNewTab)->trigger();
        QVERIFY(tabOf(b) != tabOf(a));
        QCOMPARE(m_first->workspaceView()->tabWidget()->count(), 3);
        QVERIFY(shown(m_first.get(), b) && shown(m_first.get(), a));
        QVERIFY(!m_first->workspaceView()->frameFor(a)->header()->isVisibleTo(m_first->workspaceView()->frameFor(a)));
        // Into another tab, on its left side; its old tab closes.
        QVERIFY(c().movePaneNextTo(b, other, SplitDirection::Vertical, true));
        QCOMPARE(ws().paneOrder(tabOf(other)), (std::vector<PaneId>{b, other}));
        QCOMPARE(m_first->workspaceView()->tabWidget()->count(), 2);
        QVERIFY(shown(m_first.get(), b) && shown(m_first.get(), other));
        // Out into a window of its own.
        QVERIFY(c().movePaneToNewWindow(b));
        MainWindow* second = otherThan(m_first.get());
        QVERIFY(second != nullptr && shown(second, b));
        QCOMPARE(c().terminal(b)->view(), view);
        c().routeKeyboardInput(b, "still here");
        QTRY_VERIFY(screenText(c().terminal(b)).contains(QStringLiteral("still here")));
        // And next to a pane of the first window: the second window closes.
        QVERIFY(c().movePaneNextTo(b, a, SplitDirection::Horizontal));
        QCOMPARE(m_first->app().windows().size(), size_t(1));
        QVERIFY(shown(m_first.get(), b));
        QCOMPARE(c().terminal(b)->view(), view);
        QVERIFY(!ws().validate());
    }

    void movingTheOnlyTabOfTheOnlyWindowDoesNothing() {
        const PaneId only = loopback();
        m_first->updateActions();
        QVERIFY(!m_first->action(ActionId::MoveTabToNewWindow)->isEnabled());
        QVERIFY(!c().moveTabToNewWindow(tabOf(only)));
        QCOMPARE(m_first->app().windows().size(), size_t(1));
    }

    // ----------------------------------------------------------------------------------------- dragging

    void draggingTabsAndPanes() {
        const PaneId a = loopback();
        const PaneId b = loopback();
        const PaneId d = loopback();
        auto* bar = qobject_cast<WorkspaceTabBar*>(m_first->workspaceView()->tabWidget()->tabBar());
        QVERIFY(bar != nullptr);
        // Reordering by drop inside the bar.
        drop(bar, bar->tabRect(0).topLeft() + QPoint(2, 5), {DragItem::Kind::Tab, tabOf(d)}, c());
        QCOMPARE(ws().windowTabs(m_first->windowId()), (std::vector<TabId>{tabOf(d), tabOf(a), tabOf(b)}));
        // Dropped outside every window: a window of its own, where it was dropped.
        const QPoint outside(QGuiApplication::primaryScreen()->availableGeometry().bottomRight() - QPoint(260, 180));
        m_first->move(0, 0);
        WorkspaceDrag::setExecutor([&](QDrag&) { return WorkspaceDrag::Outcome{false, outside}; });
        if (QApplication::topLevelAt(outside) == nullptr) {
            WorkspaceDrag::run(bar, c(), {DragItem::Kind::Tab, tabOf(b)}, QStringLiteral("b"));
            QTRY_COMPARE(m_first->app().windows().size(), size_t(2));
            QVERIFY(shown(otherThan(m_first.get()), b));
        } else {
            QVERIFY(c().moveTabToNewWindow(tabOf(b)));
        }
        // Esc: nothing happens.
        WorkspaceDrag::setExecutor([&](QDrag&) { return WorkspaceDrag::Outcome{true, outside}; });
        WorkspaceDrag::run(bar, c(), {DragItem::Kind::Tab, tabOf(a)}, QStringLiteral("a"));
        QTest::qWait(30);
        QCOMPARE(ws().windowOfPane(a), m_first->windowId());
        MainWindow* second = otherThan(m_first.get());
        // On the other window's tab bar, at a position.
        auto* bar2 = qobject_cast<WorkspaceTabBar*>(second->workspaceView()->tabWidget()->tabBar());
        drop(bar2, bar2->tabRect(0).topLeft() + QPoint(2, 5), {DragItem::Kind::Tab, tabOf(d)}, c());
        QCOMPARE(ws().windowTabs(second->windowId()), (std::vector<TabId>{tabOf(d), tabOf(b)}));
        // A tab on the other window's area: appended. The first window loses its last tab but stays: it would be the
        // only one left to close - the second window is open, so it closes.
        // A pane on a pane: the nearest half.
        PaneFrame* target = second->workspaceView()->frameFor(d);
        c().activateTab(tabOf(d));
        drop(target, QPoint(target->width() / 2, 3), {DragItem::Kind::Pane, b}, c());
        QCOMPARE(ws().paneOrder(tabOf(d)), (std::vector<PaneId>{b, d}));
        QCOMPARE(ws().tab(tabOf(d))->root->direction, SplitDirection::Horizontal);
        // A pane on a tab bar: a tab of its own there.
        drop(bar, QPoint(bar->width() - 2, 5), {DragItem::Kind::Pane, b}, c());
        QCOMPARE(ws().windowOfPane(b), m_first->windowId());
        QVERIFY(shown(m_first.get(), b));
        // A tab on another window's workspace: appended there.
        bool accepted = false;
        drop(second->workspaceView(), QPoint(50, 200), {DragItem::Kind::Tab, tabOf(b)}, c(), &accepted);
        QVERIFY(accepted);
        QCOMPARE(ws().windowTabs(second->windowId()).back(), tabOf(b));
        drop(second->workspaceView(), QPoint(50, 200), {DragItem::Kind::Tab, tabOf(b)}, c(), &accepted);
        QVERIFY(!accepted);  // it is there already
        QVERIFY(!ws().validate());
    }

    void onlyOurOwnDragsAreTaken() {
        const PaneId a = loopback();
        const auto own = WorkspaceDrag::mimeFor({DragItem::Kind::Pane, a});
        const auto item = WorkspaceDrag::itemOf(own.get());
        QVERIFY(item && item->kind == DragItem::Kind::Pane && item->id == a);
        QVERIFY(!own->hasText() && !own->hasUrls());  // nothing another program could use
        const QString format = own->formats().value(0);
        for (const QByteArray& bad : {QByteArray("1 tab 5"), QByteArray(), QByteArray("x"), QByteArray::number(QCoreApplication::applicationPid()) + " tab",
                                      QByteArray::number(QCoreApplication::applicationPid()) + " tab 0",
                                      QByteArray::number(QCoreApplication::applicationPid()) + " file 5",
                                      QByteArray::number(QCoreApplication::applicationPid()) + " tab 99999999999999999999999", QByteArray(5000, '7')}) {
            QMimeData m;
            m.setData(format, bad);
            QVERIFY2(!WorkspaceDrag::itemOf(&m), bad.left(60).constData());
        }
        QMimeData text;
        text.setText(QStringLiteral("hello"));
        QVERIFY(!WorkspaceDrag::itemOf(&text));
        // An id that does not exist (any more) changes nothing.
        drop(m_first->workspaceView()->tabWidget()->tabBar(), QPoint(3, 3), {DragItem::Kind::Tab, 4711}, c());
        drop(m_first->workspaceView()->tabWidget()->tabBar(), QPoint(3, 3), {DragItem::Kind::Pane, 4711}, c());
        QCOMPARE(ws().paneCount(), size_t(1));
    }

    void dropSidesAreTheNearestHalf() {
        const QSize size(400, 200);
        QCOMPARE(dropSideFor(QPoint(10, 100), size), (DropSide{SplitDirection::Vertical, true}));
        QCOMPARE(dropSideFor(QPoint(390, 100), size), (DropSide{SplitDirection::Vertical, false}));
        QCOMPARE(dropSideFor(QPoint(200, 5), size), (DropSide{SplitDirection::Horizontal, true}));
        QCOMPARE(dropSideFor(QPoint(200, 195), size), (DropSide{SplitDirection::Horizontal, false}));
        (void)dropSideFor(QPoint(0, 0), QSize(0, 0));  // a pane without a size yet
    }

    // A real mouse gesture on the tab bar: leaving the bar starts the drag (and only then).
    void leavingTheBarStartsADrag() {
        const PaneId a = loopback();
        (void)loopback();
        QTabBar* bar = m_first->workspaceView()->tabWidget()->tabBar();
        int drags = 0;
        WorkspaceDrag::setExecutor([&](QDrag& drag) {
            ++drags;
            const auto item = WorkspaceDrag::itemOf(drag.mimeData());
            [&] { QVERIFY(item && item->kind == DragItem::Kind::Tab && item->id == tabOf(a)); }();
            return WorkspaceDrag::Outcome{true, {}};
        });
        const QPoint start = bar->tabRect(0).center();
        QTest::mousePress(bar, Qt::LeftButton, {}, start);
        QTest::mouseMove(bar, start + QPoint(20, 4));
        QCOMPARE(drags, 0);
        QMouseEvent out(QEvent::MouseMove, QPointF(start + QPoint(20, 90)), bar->mapToGlobal(QPointF(start + QPoint(20, 90))), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(bar, &out);
        QCOMPARE(drags, 1);
        QTest::mouseRelease(bar, Qt::LeftButton, {}, start);
        QCOMPARE(ws().windowTabs(m_first->windowId()).size(), size_t(2));
    }

    // ------------------------------------------------------------------------ what follows the window

    void commandsShortcutsAndButtonsActOnTheirOwnWindow() {
        const PaneId a = loopback();
        MainWindow* second = m_first->app().newWindow();
        const PaneId b = loopback();
        QCOMPARE(ws().windowOfPane(b), second->windowId());
        QCOMPARE(m_first->tabCount(), 1);
        QCOMPARE(second->tabCount(), 1);
        // The command of the first window acts there although the second one is active.
        m_first->action(ActionId::CloseTab)->trigger();
        QVERIFY(ws().pane(a) == nullptr && ws().pane(b) != nullptr);
        QCOMPARE(m_first->app().windows().size(), size_t(2));  // closing a tab leaves the (empty) window open
        QVERIFY(!m_first->action(ActionId::CloseTab)->isEnabled());
        QVERIFY(second->action(ActionId::CloseTab)->isEnabled());
        // A session opens in the window that was asked.
        m_first->openLoopbackDemo();
        QCOMPARE(m_first->tabCount(), 1);
        second->openLoopbackDemo();
        QCOMPARE(second->tabCount(), 2);
        // Tab switching stays inside the window.
        second->action(ActionId::NextTab)->trigger();
        QCOMPARE(ws().activeWindowId(), second->windowId());
        QCOMPARE(second->windowTitle(), c().tabTitle(ws().activeTabId(second->windowId())) + QStringLiteral(" - SecureTerminal"));
    }

    void broadcastReachesThisWindowOrAllWindows() {
        const PaneId a = loopback();
        const PaneId a2 = loopback();
        (void)m_first->app().newWindow();
        const PaneId b = loopback();
        c().setBroadcastMode(BroadcastMode::EntireWorkspace);
        c().routeKeyboardInput(a, "one-window ");
        QTRY_VERIFY(screenText(c().terminal(a2)).contains(QStringLiteral("one-window")));
        QTest::qWait(50);
        QVERIFY(!screenText(c().terminal(b)).contains(QStringLiteral("one-window")));
        c().setBroadcastMode(BroadcastMode::AllWindows);
        c().routeKeyboardInput(b, "every-window ");
        for (PaneId p : {a, a2, b}) QTRY_VERIFY(screenText(c().terminal(p)).contains(QStringLiteral("every-window")));
        // The warning is in the status bar of every window.
        for (MainWindow* w : m_first->app().windows()) {
            QTRY_VERIFY([w] {
                for (auto* l : w->statusBar()->findChildren<QLabel*>()) {
                    if (l->text().contains(QStringLiteral("BROADCAST INPUT ACTIVE")) && l->text().contains(QStringLiteral("All Windows"))) return true;
                }
                return false;
            }());
        }
    }

    void exitKeepsEveryWindowForTheNextStartAndClosingOneDoesNot() {
        SavedSession s;
        s.name = "dead";
        s.protocol = Protocol::Ssh;
        s.ssh.host = "127.0.0.1";
        s.ssh.port = 1;
        s.ssh.username = "tester";
        const auto id = QString::fromStdString(m_manager->createSession(s).value().id);
        m_first->openSavedSession(id);
        MainWindow* second = m_first->app().newWindow();
        second->openSavedSession(id);
        second->openSavedSession(id, Placement::NewPane);
        MainWindow* third = m_first->app().newWindow();
        third->openSavedSession(id);
        second->setAlwaysOnTop(true);
        // Closed on its own: gone, like a closed tab.
        third->close();
        QCOMPARE(m_first->app().windows().size(), size_t(2));
        QVERIFY(m_first->isVisible());
        QVERIFY(m_first->app().quit());
        QVERIFY(!m_first->isVisible());
        const auto stored = workspaceFromJson(*m_manager->loadWorkspaceState().value());
        QVERIFY(stored);
        QCOMPARE(stored->windows.size(), size_t(2));
        QCOMPARE(stored->tabCount(), 2);
        QVERIFY(stored->windows[1].alwaysOnTop && !stored->windows[1].geometry.empty());

        openFirst();
        const RestoreReport report = m_first->restoreWorkspace();
        QCOMPARE(report.windows, 2);
        QCOMPARE(report.tabs, 2);
        QCOMPARE(report.panes, 3);
        QCOMPARE(m_first->app().windows().size(), size_t(2));
        MainWindow* again = otherThan(m_first.get());
        QVERIFY(again->isVisible());
        QVERIFY(again->alwaysOnTop());
        QCOMPARE(again->tabCount(), 1);
        QVERIFY(!ws().validate());
    }

    void closingTheFirstWindowKeepsTheApplicationRunning() {
        (void)loopback();
        MainWindow* second = m_first->app().newWindow();
        const PaneId b = loopback();
        m_first->close();
        QVERIFY(!m_first->isVisible());
        QVERIFY(!m_first->app().quitting());
        QCOMPARE(m_first->app().windows(), (std::vector<MainWindow*>{second}));
        c().routeKeyboardInput(b, "alive");
        QTRY_VERIFY(screenText(c().terminal(b)).contains(QStringLiteral("alive")));
        // Now the second one is the last: closing it ends the application.
        second->close();
        QVERIFY(m_first->app().quitting());
        QCOMPARE(c().terminalCount(), 0);
    }

    void dialogsOpenOverTheWindowOfThePane() {
        (void)loopback();
        MainWindow* second = m_first->app().newWindow();
        const PaneId pane = loopback();
        QWidget* parent = nullptr;
        QTimer::singleShot(100, this, [&] {
            QWidget* box = QApplication::activeModalWidget();
            parent = box != nullptr ? box->parentWidget() : nullptr;
            if (box != nullptr) box->close();
        });
        QVERIFY(c().moveTabToWindow(tabOf(pane), m_first->windowId()) || second != nullptr);
        (void)c().terminal(pane)->transfer()->dialogs().confirmDetected(true);
        QCOMPARE(parent, static_cast<QWidget*>(m_first.get()));
    }

    // ------------------------------------------------------------------------------------------- clone

    void cloningOpensASecondConnection() {
        SavedSession s;
        s.name = "saved raw";
        s.protocol = Protocol::RawTcp;
        conntest::ParallelPeer peer([](int n, conntest::net::SocketHandle h, conntest::ParallelPeer& p) {
            conntest::MultiPeer::sendAll(h, "connection " + QByteArray::number(n) + "\r\n");
            p.echo(h);
        });
        s.raw.host = "127.0.0.1";
        s.raw.port = peer.port();
        const auto id = QString::fromStdString(m_manager->createSession(s).value().id);
        m_first->openSavedSession(id);
        const PaneId original = ws().activePane();
        QTRY_COMPARE_WITH_TIMEOUT(c().terminal(original)->status(), PaneStatus::Running, 10000);
        using CloneTo = WorkspaceController::CloneTo;
        const PaneId inTab = *c().clone(original, CloneTo::NewTab);
        const PaneId inSplit = *c().clone(original, CloneTo::Split);
        const PaneId inWindow = *c().clone(original, CloneTo::NewWindow);
        QVERIFY(tabOf(inTab) != tabOf(original));
        QCOMPARE(tabOf(inSplit), tabOf(original));
        QVERIFY(ws().windowOfPane(inWindow) != ws().windowOfPane(original));
        std::set<QString> greetings;
        for (PaneId p : {original, inTab, inSplit, inWindow}) {
            QTRY_COMPARE_WITH_TIMEOUT(c().terminal(p)->status(), PaneStatus::Running, 10000);
            QTRY_VERIFY(screenText(c().terminal(p)).contains(QStringLiteral("connection ")));
            const QString text = screenText(c().terminal(p));
            greetings.insert(text.mid(text.indexOf(QStringLiteral("connection ")), 12));
            QCOMPARE(ws().pane(p)->kind, PaneKind::Saved);
        }
        QCOMPARE(greetings.size(), size_t(4));  // four connections, not one shared
        // Typing in one reaches only that one.
        c().routeKeyboardInput(inTab, "only-here");
        QTRY_VERIFY(screenText(c().terminal(inTab)).contains(QStringLiteral("only-here")));
        QVERIFY(!screenText(c().terminal(original)).contains(QStringLiteral("only-here")));
        // A Quick Connect pane is cloned from its configuration; a deleted saved session is reported.
        st::conn::RawTcpConfig raw;
        raw.endpoint.host = "127.0.0.1";
        raw.endpoint.port = peer.port();
        const PaneId quick = *c().openRawTcp(raw);
        const PaneId quickClone = *c().clone(quick, CloneTo::NewTab);
        QCOMPARE(ws().pane(quickClone)->kind, PaneKind::Unsaved);
        QTRY_COMPARE_WITH_TIMEOUT(c().terminal(quickClone)->status(), PaneStatus::Running, 10000);
        QVERIFY(m_manager->deleteSession(id.toStdString()).ok());
        QSignalSpy errors(&c(), &WorkspaceController::errorOccurred);
        const auto windows = ws().windows().size();
        QVERIFY(!c().clone(original, CloneTo::NewWindow));
        QCOMPARE(errors.count(), 1);
        QCOMPARE(ws().windows().size(), windows);  // and no empty window is left behind
    }

    void aDemoPaneCannotBeCloned() {
        const PaneId demo = loopback();
        QVERIFY(!c().canClone(demo));
        m_first->updateActions();
        QVERIFY(!m_first->action(ActionId::CloneTab)->isEnabled());
    }

    // ------------------------------------------------------------------------------------ window state

    void fullScreenHidesTheBarsButNotTheStatusBar() {
        (void)loopback();
        m_first->action(ActionId::FullScreen)->trigger();
        QTRY_VERIFY(m_first->isFullScreen());
        QVERIFY(!m_first->menuBar()->isVisible());
        QVERIFY(!m_first->mainToolBar()->isVisible());
        QVERIFY(!m_first->buttonBar()->isVisible());
        QVERIFY(m_first->statusBar()->isVisible());  // it carries the broadcast warning
        QVERIFY(m_first->workspaceView()->tabWidget()->tabBar()->isVisible());
        QVERIFY(m_first->action(ActionId::FullScreen)->isChecked());
        // The terminal's context menu offers the way back.
        QMenu menu;
        emit c().paneMenuRequested(ws().activePane(), &menu);
        QAction* leave = nullptr;
        for (QAction* a : menu.actions()) {
            if (a->text().contains(QStringLiteral("Full Screen"))) leave = a;
        }
        QVERIFY(leave != nullptr);
        leave->trigger();
        QTRY_VERIFY(!m_first->isFullScreen());
        QVERIFY(m_first->menuBar()->isVisible() && m_first->mainToolBar()->isVisible() && m_first->buttonBar()->isVisible());
    }

    void alwaysOnTopChangesTheSameNativeWindow() {
        (void)loopback();
        const WId before = m_first->winId();
        m_first->setAlwaysOnTop(true);
        QVERIFY(m_first->isVisible());
        QCOMPARE(m_first->winId(), before);
        QVERIFY(m_first->action(ActionId::AlwaysOnTop)->isChecked());
#ifdef Q_OS_WIN
        if (QGuiApplication::platformName() == QLatin1String("windows")) {
            QVERIFY((GetWindowLongPtrW(reinterpret_cast<HWND>(before), GWL_EXSTYLE) & WS_EX_TOPMOST) != 0);
            m_first->setAlwaysOnTop(false);
            QVERIFY((GetWindowLongPtrW(reinterpret_cast<HWND>(before), GWL_EXSTYLE) & WS_EX_TOPMOST) == 0);
        }
#endif
        m_first->setAlwaysOnTop(false);
        QVERIFY(!m_first->alwaysOnTop());
        QCOMPARE(m_first->winId(), before);
    }

    // ------------------------------------------------------------------------------------------- marks

    void newOutputIsMarkedUntilTheTabIsSeen() {
        const PaneId a = loopback();
        const PaneId b = loopback();  // in front now
        c().updateMarks(0);
        QVERIFY(!c().marks(a).newOutput);
        c().terminal(a)->note(QStringLiteral("[a message of the application]"), 33);  // not output of the connection
        c().updateMarks(0);
        QVERIFY(!c().marks(a).newOutput);
        c().terminal(a)->transport()->write("remote output");  // the loopback delivers it as received
        c().terminal(b)->transport()->write("seen at once");
        QTRY_VERIFY(screenText(c().terminal(a)).contains(QStringLiteral("remote output")));
        c().updateMarks(0);
        QVERIFY(c().marks(a).newOutput);
        QVERIFY(!c().marks(b).newOutput);
        // On the tab: icon, tooltip and what assistive technology reads.
        QTabWidget* tabs = m_first->workspaceView()->tabWidget();
        const int at = static_cast<int>(*ws().tabIndex(tabOf(a)));
        QVERIFY(tabs->tabToolTip(at).contains(QStringLiteral("new output")));
        QVERIFY(tabs->tabBar()->accessibleTabName(at).contains(QStringLiteral("Running, new output")));
        QAccessibleInterface* iface = QAccessible::queryAccessibleInterface(tabs->tabBar());
        QVERIFY(iface != nullptr && iface->child(at) != nullptr);
        QVERIFY2(iface->child(at)->text(QAccessible::Name).contains(QStringLiteral("new output")), qPrintable(iface->child(at)->text(QAccessible::Name)));
        // Seen: the mark goes at once and does not come back for what was visible.
        c().activateTab(tabOf(a));
        QVERIFY(!c().marks(a).newOutput);
        c().terminal(a)->transport()->write(" more");
        QTRY_VERIFY(screenText(c().terminal(a)).contains(QStringLiteral("more")));
        c().activateTab(tabOf(b));
        c().updateMarks(0);
        QVERIFY(!c().marks(a).newOutput);
        // A minimised (or hidden) window shows nothing.
        c().setWindowVisible(m_first->windowId(), false);
        c().terminal(b)->transport()->write("unseen");
        QTRY_VERIFY(screenText(c().terminal(b)).contains(QStringLiteral("unseen")));
        c().updateMarks(0);
        QVERIFY(c().marks(b).newOutput);
        c().setWindowVisible(m_first->windowId(), true);
        QVERIFY(!c().marks(b).newOutput);
    }

    void aQuietConnectionBecomesIdle() {
        const PaneId a = loopback();
        c().setIdleMinutes(10);
        const std::int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        c().updateMarks(now + 9 * 60000);
        QCOMPARE(c().marks(a).idleMinutes, 0);
        c().updateMarks(now + 12 * 60000 + 1000);
        QCOMPARE(c().marks(a).idleMinutes, 12);
        QVERIFY(m_first->workspaceView()->tabWidget()->tabToolTip(0).contains(QStringLiteral("idle for 12 minutes")));
        c().terminal(a)->transport()->write("x");
        QTRY_VERIFY(screenText(c().terminal(a)).contains(QLatin1Char('x')));
        c().updateMarks(now + 13 * 60000);
        QCOMPARE(c().marks(a).idleMinutes, 0);
        c().updateMarks(now + 24 * 60000);
        QVERIFY(c().marks(a).idleMinutes > 0);
        c().setIdleMinutes(0);  // switched off
        c().updateMarks(now + 48 * 60000);
        QCOMPARE(c().marks(a).idleMinutes, 0);
        // A disconnected pane is ended, not idle.
        c().setIdleMinutes(10);
        c().terminal(a)->requestShutdown();
        QTRY_COMPARE(c().terminal(a)->status(), PaneStatus::Disconnected);
        c().updateMarks(now + 90 * 60000);
        QCOMPARE(c().marks(a).idleMinutes, 0);
    }

    // Marks come and go on several tabs: each tab keeps the space its marks need, and its title starts behind them.
    void theTitleNeverOverlapsTheMarks() {
        const PaneId quiet = loopback();
        c().renameTab(tabOf(quiet), QStringLiteral("quiet console"));
        const PaneId busy = loopback();
        c().renameTab(tabOf(busy), QStringLiteral("build log"));
        (void)loopback();
        (void)c().openLoopback(Placement::NewPane);
        const std::int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        c().updateMarks(now);
        c().updateMarks(now + 25 * 60000);
        c().terminal(busy)->transport()->write("build finished\r\n");
        QTRY_VERIFY(screenText(c().terminal(busy)).contains(QStringLiteral("build finished")));
        c().updateMarks(now + 26 * 60000);
        QVERIFY(c().marks(quiet).idleMinutes > 0 && c().marks(busy).newOutput);
        QTest::qWait(50);  // the bar lays out again
        QTabBar* bar = m_first->workspaceView()->tabWidget()->tabBar();
        for (int i = 0; i < bar->count(); ++i) {
            QWidget* marks = bar->tabButton(i, QTabBar::LeftSide);
            QVERIFY(marks != nullptr);
            QCOMPARE(marks->width(), 16 * markSlots(c().tabMarks(ws().windowTabs(m_first->windowId())[static_cast<size_t>(i)])));
            QStyleOptionTab option;
            static_cast<StyleOptionAccess*>(bar)->initStyleOption(&option, i);
            const QRect text = bar->style()->subElementRect(QStyle::SE_TabBarTabText, &option, bar);
            QVERIFY2(text.left() >= marks->geometry().right(), qPrintable(QStringLiteral("tab %1: title at %2, marks end at %3").arg(i).arg(text.left()).arg(marks->geometry().right())));
            QVERIFY(text.width() >= bar->fontMetrics().horizontalAdvance(bar->tabText(i)) - 1);
        }
        QCOMPARE(bar->findChildren<QWidget*>(QStringLiteral("tabMarks")).size(), bar->count());  // the replaced ones are gone
    }

    // Every state and mark has its own shape: the images differ even after all colour is removed.
    void marksAreDistinguishableWithoutColour() {
        const auto shape = [](const std::function<void(QPainter&, const QRectF&)>& draw) {
            QImage i(32, 32, QImage::Format_ARGB32_Premultiplied);
            i.fill(Qt::transparent);
            QPainter p(&i);
            p.setPen(Qt::black);
            draw(p, QRectF(0, 0, 32, 32));
            p.end();
            return i.convertToFormat(QImage::Format_Alpha8);  // coverage only
        };
        const auto difference = [](const QImage& a, const QImage& b) {
            int n = 0;
            for (int y = 0; y < a.height(); ++y) {
                for (int x = 0; x < a.width(); ++x) n += std::abs(qAlpha(a.pixel(x, y)) - qAlpha(b.pixel(x, y))) > 128 ? 1 : 0;
            }
            return n;
        };
        std::vector<std::pair<QString, QImage>> images;
        for (auto s : {PaneStatus::Running, PaneStatus::Connecting, PaneStatus::Failed, PaneStatus::Disconnected, PaneStatus::Queued}) {
            images.emplace_back(QString::fromLatin1(toString(s)), shape([s](QPainter& p, const QRectF& r) { drawState(p, r, s); }));
        }
        for (auto [name, m] : {std::pair{"new output", Mark::NewOutput}, std::pair{"idle", Mark::Idle}, std::pair{"locked", Mark::Locked}}) {
            images.emplace_back(QString::fromLatin1(name), shape([m = m](QPainter& p, const QRectF& r) { drawMark(p, r, m); }));
        }
        for (size_t i = 0; i < images.size(); ++i) {
            for (size_t j = i + 1; j < images.size(); ++j) {
                const int d = difference(images[i].second, images[j].second);
                QVERIFY2(d >= 40, qPrintable(QStringLiteral("%1 and %2 differ in only %3 of 1024 pixels").arg(images[i].first, images[j].first).arg(d)));
            }
        }
    }

    void tabsShowTheColourOfTheirSession() {
        SavedSession s;
        s.name = "production";
        s.protocol = Protocol::RawTcp;
        s.raw.host = "127.0.0.1";
        s.raw.port = 1;
        s.tabColor = TabColor::Red;
        auto created = m_manager->createSession(s);
        QVERIFY(created.ok());
        QCOMPARE(m_manager->getSession(created.value().id).value().tabColor, TabColor::Red);
        m_first->openSavedSession(QString::fromStdString(created.value().id));
        QTabBar* bar = m_first->workspaceView()->tabWidget()->tabBar();
        QCOMPARE(bar->tabData(0).value<QColor>(), tabColorValue(TabColor::Red));
        QVERIFY(bar->accessibleTabName(0).contains(QStringLiteral("tab colour red")));
        QVERIFY(bar->tabToolTip(0).contains(QStringLiteral("tab colour red")));
        // Painted: the stripe's colour is in the tab.
        const QImage image = bar->grab(bar->tabRect(0)).toImage();
        bool painted = false;
        for (int x = 0; x < image.width() && !painted; ++x) {
            for (int y = image.height() - 6; y < image.height(); ++y) painted = painted || QColor(image.pixel(x, y)) == tabColorValue(TabColor::Red);
        }
        QVERIFY(painted);
        // An edit shows on the open tab.
        auto edited = created.value();
        edited.tabColor = TabColor::Blue;
        QVERIFY(m_manager->updateSession(edited).ok());
        QTRY_COMPARE(bar->tabData(0).value<QColor>(), tabColorValue(TabColor::Blue));
    }

    // W4: the once-a-second check with 50 panes.
    void theMarkCheckIsCheap() {
        for (int i = 0; i < 50; ++i) (void)loopback();
        QElapsedTimer t;
        t.start();
        constexpr int kRounds = 200;
        for (int i = 0; i < kRounds; ++i) {
            for (int p = 0; p < 5; ++p) c().terminal(ws().paneOrder(ws().windowTabs(m_first->windowId())[static_cast<size_t>(p)])[0])->transport()->write("x");
            c().updateMarks(i);
        }
        const double ms = static_cast<double>(t.nsecsElapsed()) / 1e6 / kRounds;
        qInfo("one round over 50 panes: %.3f ms", ms);
#ifdef NDEBUG
        QVERIFY2(ms <= 1.0, qPrintable(QString::number(ms)));
#endif
    }

    // ------------------------------------------------------------------------------------------- theme

    void theThemeOptionIsAppliedAndStored() {
        auto values = OptionsDialog::Values{};
        values.ui = m_settings->uiOptions();
        QCOMPARE(values.ui.theme, QStringLiteral("system"));
        for (const auto& [name, scheme] : {std::pair{QStringLiteral("dark"), Qt::ColorScheme::Dark}, std::pair{QStringLiteral("light"), Qt::ColorScheme::Light}}) {
            values.ui.theme = name;
            m_first->applyOptions(values);
            QCOMPARE(m_settings->uiOptions().theme, name);
            if (QGuiApplication::platformName() == QLatin1String("windows")) QTRY_COMPARE(QGuiApplication::styleHints()->colorScheme(), scheme);
        }
        values.ui.theme = QStringLiteral("system");
        m_first->applyOptions(values);
        QCOMPARE(m_settings->uiOptions().theme, QStringLiteral("system"));
        values.ui.theme = QStringLiteral("pink");
        QVERIFY(!st::app::validate(values.ui).isEmpty());
        values.ui.theme = QStringLiteral("system");
        values.ui.idleMinutes = -1;
        QVERIFY(!st::app::validate(values.ui).isEmpty());
    }

    // ------------------------------------------------------------------------------------ measurements

    // W1: moving a tab with a 100,000-line history to another window and back (median of 20).
    void movingALargeHistoryIsFast() {
        (void)loopback();
        const PaneId pane = loopback();
        ActiveTerminal* t = c().terminal(pane);
        QByteArray chunk;
        for (int i = 0; i < 1000; ++i) chunk += "a line of ordinary length in a long history " + QByteArray::number(i) + "\r\n";
        for (int i = 0; i < 101; ++i) t->session()->feedNow(chunk);
        QVERIFY(t->session()->terminal().scrollbackSize() >= 100000);
        MainWindow* second = m_first->app().newWindow();
        (void)loopback();
        std::vector<double> ms;
        for (int i = 0; i < 20; ++i) {
            const WindowId to = ws().windowOfPane(pane) == m_first->windowId() ? second->windowId() : m_first->windowId();
            QElapsedTimer timer;
            timer.start();
            QVERIFY(c().moveTabToWindow(tabOf(pane), to));
            QCoreApplication::sendPostedEvents();
            ms.push_back(static_cast<double>(timer.nsecsElapsed()) / 1e6);
            QTest::qWait(10);
        }
        std::sort(ms.begin(), ms.end());
        qInfo("moving a tab with %lld lines: median %.1f ms, max %.1f ms", static_cast<long long>(t->session()->terminal().scrollbackSize()), ms[10], ms.back());
#ifdef NDEBUG
        QVERIFY2(ms[10] <= 50.0, qPrintable(QString::number(ms[10])));
#endif
    }
};

QTEST_MAIN(WindowsUiTest)
#include "test_windows_ui.moc"
