// Offscreen tests of the workspace layer: controller (lifecycle, placement, queueing, reconnect, restore), the widget
// rendering of the model, input/resize/output routing, shortcuts and the main window actions.
// Uses loopback terminals (no process), real local shells (ConPTY) in a few tests, and SSH connections to a closed port /
// a silent listener (no real server needed) to exercise failure and queueing.
#include <QApplication>
#include <QKeyEvent>
#include <QElapsedTimer>
#include <QMenu>
#include <QMenuBar>
#include <QSignalSpy>
#include <QSplitter>
#include <QSplitterHandle>
#include <QTabBar>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QtTest>
#include <filesystem>
#include <winsock2.h>
#include <ws2tcpip.h>

#include "app/Settings.h"
#include "security/InMemoryCredentialStore.h"
#include "sessions/SessionManager.h"
#include "shell/ShellDiscovery.h"
#include "terminal/LoopbackTransport.h"
#include "terminal/TerminalSession.h"
#include "ui/ActiveTerminal.h"
#include "ui/MainWindow.h"
#include "ui/ShortcutRegistry.h"
#include "ui/WorkspaceController.h"
#include "ui/WorkspaceView.h"
#include "ui/terminal/TerminalView.h"
#include "workspace/WorkspaceState.h"

using namespace st::ui;
using namespace st::workspace;
using st::sessions::Protocol;
using st::sessions::SavedSession;
using st::sessions::SessionManager;

namespace {

// Drags the first handle of a (horizontal) splitter by dx pixels with real mouse events.
void dragHandle(QSplitter* s, int dx) {
    QSplitterHandle* h = s->handle(1);
    const QPoint start = h->rect().center();
    QTest::mousePress(h, Qt::LeftButton, {}, start);
    QTest::mouseMove(h, start + QPoint(dx, 0));
    QTest::mouseRelease(h, Qt::LeftButton, {}, start + QPoint(dx, 0));
}

std::string rowText(const st::term::Terminal& t, int row) {
    std::string out;
    for (const auto& c : t.screen().row(row).cells) {
        if (!c.isContinuation()) {
            st::term::appendCellText(out, c, t.clusters());
        }
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out;
}

QString screenText(ActiveTerminal* t) {
    QString all;
    for (int r = 0; r < t->session()->terminal().rows(); ++r) {
        all += QString::fromStdString(rowText(t->session()->terminal(), r)) + QLatin1Char('\n');
    }
    return all;
}

st::ssh::SshSessionConfig deadSsh(int port = 1) {
    st::ssh::SshSessionConfig c;
    c.host = "127.0.0.1";
    c.port = static_cast<std::uint16_t>(port);
    c.username = "tester";
    return c;
}

SavedSession sshSaved(std::string name, int port = 1) {
    SavedSession s;
    s.name = std::move(name);
    s.protocol = Protocol::Ssh;
    s.ssh.host = "127.0.0.1";
    s.ssh.port = port;
    s.ssh.username = "tester";
    return s;
}


// A listener that accepts TCP connections (via the kernel backlog) and never speaks: an SSH client connecting to it
// stays in its connecting state, which makes queueing observable without a server.
class SilentListener {
public:
    SilentListener() {
        WSADATA data;
        WSAStartup(MAKEWORD(2, 2), &data);
        m_socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (::bind(m_socket, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0 && ::listen(m_socket, 32) == 0) {
            int len = sizeof addr;
            ::getsockname(m_socket, reinterpret_cast<sockaddr*>(&addr), &len);
            m_port = ntohs(addr.sin_port);
        }
    }
    ~SilentListener() {
        if (m_socket != INVALID_SOCKET) ::closesocket(m_socket);
        WSACleanup();
    }
    [[nodiscard]] int port() const { return m_port; }

private:
    SOCKET m_socket = INVALID_SOCKET;
    int m_port = 0;
};
}  // namespace

class WorkspaceUiTest : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    std::shared_ptr<st::security::InMemoryCredentialStore> m_store;
    std::unique_ptr<SessionManager> m_manager;
    int m_counter = 0;

    void openManager() {
        m_store = std::make_shared<st::security::InMemoryCredentialStore>();
        const auto path = std::filesystem::path(m_dir.path().toStdWString()) / (L"ws" + std::to_wstring(++m_counter) + L".db");
        auto opened = SessionManager::open(path, m_store);
        QVERIFY2(opened.ok(), opened.ok() ? "" : opened.error().message.c_str());
        m_manager = std::move(opened).value();
    }

    static void configure(WorkspaceController& c, SessionManager* manager) {
        c.setSessionManager(manager);
        c.setShells(st::shell::discoverShells(st::shell::systemDiscoveryEnvironment()));
        c.setDataDirectory(QDir::tempPath());
    }

    static PaneId openLoop(WorkspaceController& c, Placement p = Placement::NewTab) {
        const auto id = c.openLoopback(p);
        return id.value_or(kNoId);
    }

    static void typeInto(QWidget* w, const char* text) { QTest::keyClicks(w, QString::fromLatin1(text)); }

private slots:
    void init() { openManager(); }
    void cleanup() { m_manager.reset(); }

    // ------------------------------------------------------------------ tabs

    void tabsAreCreatedSwitchedAndClosed() {
        WorkspaceController c;
        WorkspaceView v(c);
        v.resize(900, 500);
        v.show();
        const PaneId a = openLoop(c), b = openLoop(c), d = openLoop(c);
        QVERIFY(a && b && d);
        QCOMPARE(v.tabWidget()->count(), 3);
        QCOMPARE(v.tabWidget()->currentIndex(), 2);
        c.activateTab(c.workspace().tabs()[0]->id);
        QCOMPARE(v.tabWidget()->currentIndex(), 0);
        c.activateNextTab(false);  // wraps to the last
        QCOMPARE(v.tabWidget()->currentIndex(), 2);
        c.activateNextTab(true);
        QCOMPARE(v.tabWidget()->currentIndex(), 0);
        c.activateTabAt(1);
        QCOMPARE(c.workspace().activeTabId(), c.workspace().tabs()[1]->id);
        c.activateTabAt(99);  // ignored
        QCOMPARE(c.workspace().activeTabId(), c.workspace().tabs()[1]->id);
        c.closeTab(c.workspace().tabs()[1]->id);
        QCOMPARE(v.tabWidget()->count(), 2);
        QCOMPARE(c.terminalCount(), 2);
        QVERIFY(!c.workspace().validate());
    }

    void movingTabsKeepsWidgetAndModelInSync() {
        WorkspaceController c;
        WorkspaceView v(c);
        v.show();
        openLoop(c);
        openLoop(c);
        openLoop(c);
        const TabId first = c.workspace().tabs()[0]->id;
        QVERIFY(c.moveTab(first, 2));
        QCOMPARE(c.workspace().tabs()[2]->id, first);
        QCOMPARE(v.tabAt(2), first);
        // a drag in the tab bar updates the model
        v.tabWidget()->tabBar()->moveTab(2, 0);
        QCOMPARE(c.workspace().tabs()[0]->id, first);
        QVERIFY(!c.workspace().validate());
    }

    // ----------------------------------------------------------------- panes

    void nestedSplitsRenderAsNestedSplitters() {
        WorkspaceController c;
        WorkspaceView v(c);
        v.resize(1000, 600);
        v.show();
        const PaneId a = openLoop(c);
        c.setNewPaneDirection(SplitDirection::Horizontal);
        const PaneId b = openLoop(c, Placement::NewPane);
        c.setNewPaneDirection(SplitDirection::Vertical);
        const PaneId d = openLoop(c, Placement::NewPane);
        QVERIFY(a && b && d);
        const TabId tab = c.workspace().activeTabId();
        QSplitter* root = v.rootSplitter(tab);
        QVERIFY(root);
        QCOMPARE(root->orientation(), Qt::Vertical);  // A over (B | C)
        QCOMPARE(root->count(), 2);
        auto* inner = qobject_cast<QSplitter*>(root->widget(1));
        QVERIFY(inner);
        QCOMPARE(inner->orientation(), Qt::Horizontal);
        QCOMPARE(inner->count(), 2);
        // every pane's view lives in exactly its own frame
        QCOMPARE(v.frameFor(a)->terminalView(), v.viewFor(a));
        QCOMPARE(v.frameFor(b)->terminalView(), v.viewFor(b));
        QCOMPARE(v.frameFor(d)->terminalView(), v.viewFor(d));
        QCOMPARE(c.workspace().activePane(), d);
        QVERIFY(v.frameFor(d)->isActive());
        QVERIFY(!v.frameFor(a)->isActive());
        QVERIFY(!c.workspace().validate());
    }

    void closingPaneCollapsesSplitterAndMovesFocus() {
        WorkspaceController c;
        WorkspaceView v(c);
        v.resize(1000, 600);
        v.show();
        QVERIFY(QTest::qWaitForWindowExposed(&v));
        const PaneId a = openLoop(c);
        const PaneId b = openLoop(c, Placement::NewPane);
        const TabId tab = c.workspace().activeTabId();
        QPointer<ActiveTerminal> doomed = c.terminal(b);
        QPointer<TerminalView> doomedView = v.viewFor(b);
        c.closePane(b);
        QVERIFY(!doomed);
        QVERIFY(!doomedView);
        QCOMPARE(c.workspace().activePane(), a);
        QVERIFY(c.workspace().tab(tab)->root->isLeaf());
        QCoreApplication::processEvents();
        QVERIFY(v.rootSplitter(tab) == nullptr);  // collapsed to a single frame
        QCOMPARE(v.frameFor(a)->terminalView(), v.viewFor(a));
        QVERIFY(v.frameFor(b) == nullptr);
        // closing the last pane closes the tab
        c.closePane(a);
        QCOMPARE(v.tabWidget()->count(), 0);
        QCOMPARE(c.terminalCount(), 0);
        QVERIFY(!c.workspace().validate());
    }

    void focusFollowsActivePaneAndWrapsAround() {
        WorkspaceController c;
        WorkspaceView v(c);
        v.resize(1000, 600);
        v.show();
        QVERIFY(QTest::qWaitForWindowExposed(&v));
        v.activateWindow();
        const PaneId a = openLoop(c);
        const PaneId b = openLoop(c, Placement::NewPane);
        QTRY_VERIFY(v.viewFor(b)->hasFocus());
        c.focusNextPane(true);
        QCOMPARE(c.workspace().activePane(), a);
        QTRY_VERIFY(v.viewFor(a)->hasFocus());
        c.focusNextPane(false);
        QCOMPARE(c.workspace().activePane(), b);
        // clicking a terminal (focus-in) makes it the active pane
        v.viewFor(a)->setFocus();
        QTRY_COMPARE(c.workspace().activePane(), a);
    }

    void splitRatiosAreModelDrivenAndUserDragsUpdateTheModel() {
        WorkspaceController c;
        WorkspaceView v(c);
        v.resize(1000, 600);
        v.show();
        QVERIFY(QTest::qWaitForWindowExposed(&v));
        const PaneId a = openLoop(c);
        const PaneId b = openLoop(c, Placement::NewPane);
        QVERIFY(a && b);
        const TabId tab = c.workspace().activeTabId();
        const SplitId split = c.workspace().tab(tab)->root->id;
        c.setSplitRatio(tab, split, 0.25);
        openLoop(c, Placement::NewPane);  // any layout change re-renders the tab from the model
        QCoreApplication::processEvents();
        QSplitter* root = v.rootSplitter(tab);
        QVERIFY(root);
        QTRY_VERIFY(root->sizes().size() == 2 && root->sizes()[0] + root->sizes()[1] > 100);
        const auto sizes = root->sizes();
        const double shown = static_cast<double>(sizes[0]) / (sizes[0] + sizes[1]);
        QVERIFY2(std::abs(shown - c.workspace().tab(tab)->root->ratio) < 0.05, qPrintable(QString::number(shown)));
        // a user drag writes the ratio back
        dragHandle(root, root->width() / 2 - root->sizes()[0]);
        QTRY_VERIFY(std::abs(c.workspace().tab(tab)->root->ratio - 0.5) < 0.1);
    }

    // ----------------------------------------------------------- launching

    void placementsNewTabCurrentPaneNewPane() {
        WorkspaceController c;
        WorkspaceView v(c);
        v.show();
        const PaneId first = openLoop(c);
        const TabId tab = c.workspace().activeTabId();
        QPointer<ActiveTerminal> before = c.terminal(first);
        // current pane: same pane id and tab, different runtime terminal
        const PaneId replaced = openLoop(c, Placement::CurrentPane);
        QCOMPARE(replaced, first);
        QVERIFY(!before);
        QVERIFY(c.terminal(first) != nullptr);
        QCOMPARE(c.workspace().tabs().size(), size_t(1));
        // new pane: a split in the same tab
        const PaneId pane2 = openLoop(c, Placement::NewPane);
        QCOMPARE(c.workspace().paneOrder(tab).size(), size_t(2));
        QCOMPARE(c.workspace().activePane(), pane2);
        // new tab
        openLoop(c, Placement::NewTab);
        QCOMPARE(c.workspace().tabs().size(), size_t(2));
        QVERIFY(!c.workspace().validate());
    }

    void quickConnectProducesAnUnsavedPaneAndTouchesNoDatabase() {
        WorkspaceController c;
        configure(c, m_manager.get());
        const auto pane = c.openSsh(deadSsh());
        QVERIFY(pane);
        QCOMPARE(c.workspace().pane(*pane)->kind, PaneKind::Unsaved);
        QVERIFY(c.workspace().pane(*pane)->savedSessionId.empty());
        QCOMPARE(m_manager->listSessions().value().size(), size_t(0));
        QVERIFY(!c.workspace().snapshotTab(c.workspace().activeTabId(), true));  // not persisted
        QTRY_COMPARE_WITH_TIMEOUT(c.workspace().pane(*pane)->status, PaneStatus::Failed, 15000);
    }

    void invalidQuickConnectIsRejectedWithoutAPane() {
        WorkspaceController c;
        QSignalSpy errors(&c, &WorkspaceController::errorOccurred);
        st::ssh::SshSessionConfig bad;  // no host
        QVERIFY(!c.openSsh(bad));
        QCOMPARE(errors.count(), 1);
        QCOMPARE(c.workspace().tabs().size(), size_t(0));
    }

    void savedSessionOpenedTwiceGivesTwoIndependentConnections() {
#ifndef ST_HAVE_SSH
        QSKIP("needs an SSH-enabled build");
#endif
        WorkspaceController c;
        configure(c, m_manager.get());
        const auto saved = m_manager->createSession(sshSaved("Production")).value();
        const auto p1 = c.openSaved(QString::fromStdString(saved.id));
        const auto p2 = c.openSaved(QString::fromStdString(saved.id));
        QVERIFY(p1 && p2 && *p1 != *p2);
        QCOMPARE(c.workspace().tabs().size(), size_t(2));
        QCOMPARE(c.workspace().pane(*p1)->savedSessionId, saved.id);
        QVERIFY(c.terminal(*p1) != c.terminal(*p2));
        QVERIFY(c.terminal(*p1)->session() != c.terminal(*p2)->session());
        QVERIFY(c.terminal(*p1)->transport() != c.terminal(*p2)->transport());

        // editing the saved session does not touch live panes
        auto edited = saved;
        edited.name = "Renamed";
        QVERIFY(m_manager->updateSession(edited).ok());
        QCOMPARE(QString::fromStdString(c.workspace().pane(*p1)->title), QStringLiteral("Production"));
        // closing one does not affect the other
        QPointer<ActiveTerminal> second = c.terminal(*p2);
        c.closeTab(c.workspace().pane(*p1)->tab);
        QVERIFY(second);
        QCOMPARE(c.terminalCount(), 1);
    }

    void missingSavedSessionIsReportedNotSubstituted() {
        WorkspaceController c;
        configure(c, m_manager.get());
        QSignalSpy errors(&c, &WorkspaceController::errorOccurred);
        QVERIFY(!c.openSaved(QStringLiteral("00000000-0000-4000-8000-0000000000aa")));
        QCOMPARE(errors.count(), 1);
        QCOMPARE(c.workspace().tabs().size(), size_t(0));
    }

    void savedLocalSessionLaunchesARealShell() {
        const auto shells = st::shell::discoverShells(st::shell::systemDiscoveryEnvironment());
        if (shells.empty()) QSKIP("no local shell available");
        WorkspaceController c;
        configure(c, m_manager.get());
        SavedSession s;
        s.name = "Local";
        s.protocol = Protocol::LocalShell;
        const auto saved = m_manager->createSession(s).value();
        const auto pane = c.openSaved(QString::fromStdString(saved.id));
        QVERIFY(pane);
        QTRY_COMPARE_WITH_TIMEOUT(c.workspace().pane(*pane)->status, PaneStatus::Running, 15000);
        c.closeTab(c.workspace().activeTabId());  // must not hang or leave a process behind
        QCOMPARE(c.terminalCount(), 0);
    }

    // ------------------------------------------------------------- routing

    void inputGoesOnlyToTheActivePane() {
        WorkspaceController c;
        WorkspaceView v(c);
        v.resize(1000, 600);
        v.show();
        QVERIFY(QTest::qWaitForWindowExposed(&v));
        v.activateWindow();
        const PaneId a = openLoop(c);
        const PaneId b = openLoop(c, Placement::NewPane);
        const PaneId other = openLoop(c);  // second tab
        c.activateTab(c.workspace().pane(a)->tab);
        c.focusPane(a);
        QTRY_VERIFY(QApplication::focusWidget() == v.viewFor(a));
        typeInto(QApplication::focusWidget(), "alpha");
        QTRY_VERIFY(screenText(c.terminal(a)).contains("alpha"));
        c.focusPane(b);
        QTRY_VERIFY(QApplication::focusWidget() == v.viewFor(b));
        typeInto(QApplication::focusWidget(), "bravo");
        QTRY_VERIFY(screenText(c.terminal(b)).contains("bravo"));
        c.activateTab(c.workspace().pane(other)->tab);
        QTRY_VERIFY(QApplication::focusWidget() == v.viewFor(other));
        typeInto(QApplication::focusWidget(), "charlie");
        QTRY_VERIFY(screenText(c.terminal(other)).contains("charlie"));
        // isolation: nothing leaked anywhere else
        QVERIFY(!screenText(c.terminal(a)).contains("bravo") && !screenText(c.terminal(a)).contains("charlie"));
        QVERIFY(!screenText(c.terminal(b)).contains("alpha") && !screenText(c.terminal(b)).contains("charlie"));
        QVERIFY(!screenText(c.terminal(other)).contains("alpha") && !screenText(c.terminal(other)).contains("bravo"));
    }

    void outputStaysInItsOwnTerminalEvenWhenInactive() {
        WorkspaceController c;
        WorkspaceView v(c);
        v.show();
        const PaneId a = openLoop(c);
        const PaneId b = openLoop(c);  // b's tab is active, a's is hidden
        c.terminal(a)->session()->enqueue("only-in-a\r\n");
        c.terminal(b)->session()->enqueue("only-in-b\r\n");
        QTRY_VERIFY(screenText(c.terminal(a)).contains("only-in-a"));  // hidden terminals keep processing
        QTRY_VERIFY(screenText(c.terminal(b)).contains("only-in-b"));
        QVERIFY(!screenText(c.terminal(a)).contains("only-in-b"));
        QVERIFY(!screenText(c.terminal(b)).contains("only-in-a"));
    }

    void resizeReachesOnlyTheResizedTerminal() {
        WorkspaceController c;
        WorkspaceView v(c);
        v.resize(1000, 600);
        v.show();
        QVERIFY(QTest::qWaitForWindowExposed(&v));
        const PaneId a = openLoop(c);
        const PaneId b = openLoop(c, Placement::NewPane);
        const PaneId other = openLoop(c);
        c.activateTab(c.workspace().pane(a)->tab);
        const auto sizeOf = [&](PaneId p) {
            return static_cast<st::terminal::LoopbackTransport*>(c.terminal(p)->transport())->size();
        };
        QTRY_VERIFY(std::abs(int(sizeOf(a).columns) - int(sizeOf(b).columns)) <= 3);  // both panes laid out (50/50)
        const auto otherBefore = sizeOf(other);
        const auto aBefore = sizeOf(a), bBefore = sizeOf(b);
        const TabId tab = c.workspace().pane(a)->tab;
        QSplitter* root = v.rootSplitter(tab);
        QVERIFY(root);
        dragHandle(root, root->width() / 5 - root->sizes()[0]);  // shrink A, grow B
        QTRY_VERIFY(sizeOf(a).columns < aBefore.columns);
        QTRY_VERIFY(sizeOf(b).columns > bBefore.columns);
        QCOMPARE(sizeOf(other).columns, otherBefore.columns);  // untouched
        QCOMPARE(sizeOf(other).rows, otherBefore.rows);
        // each transport matches its own terminal's grid, never a global size
        QCOMPARE(int(sizeOf(a).columns), c.terminal(a)->session()->terminal().cols());
        QCOMPARE(int(sizeOf(b).columns), c.terminal(b)->session()->terminal().cols());
    }

    // ------------------------------------------------------------ failures

    void failedConnectionKeepsOtherTabsAndCanBeReconnected() {
        WorkspaceController c;
        configure(c, m_manager.get());
        const PaneId healthy = openLoop(c);
        const auto failing = c.openSsh(deadSsh());
        QVERIFY(failing);
        QTRY_COMPARE_WITH_TIMEOUT(c.workspace().pane(*failing)->status, PaneStatus::Failed, 15000);
        QCOMPARE(c.workspace().pane(healthy)->status, PaneStatus::Running);
        QVERIFY(c.canReconnect(*failing));
        QVERIFY(!c.canReconnect(healthy));  // a loopback demo has nothing to reconnect to
        QPointer<ActiveTerminal> old = c.terminal(*failing);
        QVERIFY(c.reconnect(*failing));
        QVERIFY(!old);  // the old runtime session is gone
        QCOMPARE(c.workspace().tab(c.workspace().pane(*failing)->tab)->activePane, *failing);  // pane preserved
        QTRY_COMPARE_WITH_TIMEOUT(c.workspace().pane(*failing)->status, PaneStatus::Failed, 15000);
        QCOMPARE(c.workspace().pane(healthy)->status, PaneStatus::Running);
        c.closeTab(c.workspace().pane(*failing)->tab);
        QCOMPARE(c.terminalCount(), 1);
    }

    void reconnectRereadsTheSavedSession() {
        WorkspaceController c;
        configure(c, m_manager.get());
        auto saved = m_manager->createSession(sshSaved("Edited")).value();
        const auto pane = c.openSaved(QString::fromStdString(saved.id));
        QVERIFY(pane);
        QTRY_COMPARE_WITH_TIMEOUT(c.workspace().pane(*pane)->status, PaneStatus::Failed, 15000);
        // delete the saved session: reconnect must report it instead of connecting somewhere else
        QVERIFY(m_manager->deleteSession(saved.id).ok());
        QVERIFY(c.reconnect(*pane));
        QCOMPARE(c.workspace().pane(*pane)->status, PaneStatus::Failed);
        QVERIFY(c.terminal(*pane)->lastMessage().contains("no longer exists"));
    }

    void connectionAttemptsAreQueuedByPolicy() {
#ifndef ST_HAVE_SSH
        QSKIP("needs an SSH-enabled build");
#endif
        SilentListener silent;
        QVERIFY(silent.port() > 0);
        WorkspaceController c;
        configure(c, m_manager.get());
        LaunchPolicy policy;
        policy.maxConcurrentConnects = 2;
        c.setLaunchPolicy(policy);
        std::vector<PaneId> panes;
        for (int i = 0; i < 5; ++i) {
            const auto p = c.openSsh(deadSsh(silent.port()));
            QVERIFY(p);
            panes.push_back(*p);
        }
        int queued = 0, connecting = 0;
        for (PaneId p : panes) {
            const auto s = c.workspace().pane(p)->status;
            queued += s == PaneStatus::Queued;
            connecting += isConnecting(s);
        }
        QCOMPARE(connecting, 2);
        QCOMPARE(queued, 3);
        QCOMPARE(c.queuedLaunches(), 3);
        // closing a connecting tab frees a slot for the next queued launch
        c.closeTab(c.workspace().pane(panes[0])->tab);
        QCOMPARE(c.queuedLaunches(), 2);
        int connectingNow = 0;
        for (PaneId p : std::vector<PaneId>(panes.begin() + 1, panes.end())) {
            connectingNow += isConnecting(c.workspace().pane(p)->status);
        }
        QCOMPARE(connectingNow, 2);
        c.shutdown();
        c.destroyAllTerminals();  // must not hang with connections in flight
        QCOMPARE(c.terminalCount(), 0);
    }

    // ----------------------------------------------------------- persistence

    void workspaceRoundTripsThroughTheDatabase() {
        const auto s1 = m_manager->createSession(sshSaved("One")).value();
        const auto s2 = m_manager->createSession(sshSaved("Two")).value();
        {
            WorkspaceController c;
            configure(c, m_manager.get());
            c.openSaved(QString::fromStdString(s1.id));
            c.setNewPaneDirection(SplitDirection::Horizontal);
            c.openSaved(QString::fromStdString(s2.id), Placement::NewPane);
            c.openSsh(deadSsh());  // unsaved: must not be restored
            c.openLocal(QStringLiteral("cmd"));
            c.renameTab(c.workspace().tabs()[0]->id, QStringLiteral("My tab"));
            c.activateTabAt(0);
            QVERIFY(c.saveWorkspace());
            c.shutdown();
            c.destroyAllTerminals();
        }
        WorkspaceController r;
        configure(r, m_manager.get());
        const auto report = r.restoreWorkspace();
        QVERIFY(!report.skipped);
        QCOMPARE(report.tabs, 2);  // the Quick Connect tab was not persisted
        QCOMPARE(report.panes, 3);
        QCOMPARE(r.workspace().tabs().size(), size_t(2));
        const Tab* t0 = r.workspace().tabs()[0].get();
        QCOMPARE(r.workspace().displayTitle(t0->id), std::string("My tab"));
        QVERIFY(!t0->root->isLeaf());
        QCOMPARE(t0->root->direction, SplitDirection::Horizontal);
        const auto order = r.workspace().paneOrder(t0->id);
        QCOMPARE(r.workspace().pane(order[0])->savedSessionId, s1.id);
        QCOMPARE(r.workspace().pane(order[1])->savedSessionId, s2.id);
        QCOMPARE(r.workspace().activeTabId(), t0->id);
        QVERIFY(!r.workspace().validate());
        // launches are staggered, then everything has been started
        QTRY_COMPARE_WITH_TIMEOUT(r.pendingRestoreLaunches(), 0, 10000);
        QTRY_COMPARE_WITH_TIMEOUT(r.workspace().pane(order[0])->status, PaneStatus::Failed, 15000);
        r.shutdown();
        r.destroyAllTerminals();
    }

    void restoreHandlesDeletedSessions() {
        const auto keepMe = m_manager->createSession(sshSaved("Keep")).value();
        const auto doomed = m_manager->createSession(sshSaved("Doomed")).value();
        {
            WorkspaceController c;
            configure(c, m_manager.get());
            c.openSaved(QString::fromStdString(keepMe.id));
            c.openSaved(QString::fromStdString(doomed.id), Placement::NewPane);
            c.saveWorkspace();
            c.shutdown();
            c.destroyAllTerminals();
        }
        QVERIFY(m_manager->deleteSession(doomed.id).ok());
        const std::string original = m_manager->loadWorkspaceState().value().value();
        const auto restoreWith = [&](MissingAction action, QString rebind = {}) {
            (void)m_manager->saveWorkspaceState(original);  // each restore ends by saving its own (pruned) layout
            auto c = std::make_unique<WorkspaceController>();
            configure(*c, m_manager.get());
            int asked = 0;
            const auto report = c->restoreWorkspace([&](const MissingSession& m) {
                ++asked;
                [&] { QCOMPARE(m.title, QStringLiteral("Doomed")); }();
                return MissingDecision{action, rebind};
            });
            [&] { QCOMPARE(asked, 1); QCOMPARE(report.missingSessions, 1); }();
            return std::pair{std::move(c), report};
        };
        {  // Remove: the pane disappears, the tab keeps the healthy one
            auto [c, report] = restoreWith(MissingAction::Remove);
            QCOMPARE(report.removedPanes, 1);
            QCOMPARE(c->terminalCount(), 1);
            QVERIFY(c->workspace().tabs()[0]->root->isLeaf());
            c->shutdown();
            c->destroyAllTerminals();
        }
        {  // Keep: an explicit failed placeholder, no silent substitution
            auto [c, report] = restoreWith(MissingAction::Keep);
            QCOMPARE(c->terminalCount(), 2);
            const auto order = c->workspace().paneOrder(c->workspace().tabs()[0]->id);
            const PaneId placeholder = order[1];
            QTRY_COMPARE_WITH_TIMEOUT(c->workspace().pane(placeholder)->status, PaneStatus::Failed, 10000);
            QVERIFY(c->terminal(placeholder)->lastMessage().contains("no longer exists"));
            c->shutdown();
            c->destroyAllTerminals();
        }
        {  // Rebind: the pane now points at the replacement session
            const auto replacement = m_manager->createSession(sshSaved("Replacement")).value();
            auto [c, report] = restoreWith(MissingAction::Rebind, QString::fromStdString(replacement.id));
            const auto order = c->workspace().paneOrder(c->workspace().tabs()[0]->id);
            QCOMPARE(c->workspace().pane(order[1])->savedSessionId, replacement.id);
            c->shutdown();
            c->destroyAllTerminals();
        }
    }

    void unusableStoredWorkspaceIsSkippedAndLeftUntouched() {
        QVERIFY(m_manager->saveWorkspaceState("{ this is not json").ok());
        WorkspaceController c;
        configure(c, m_manager.get());
        const auto report = c.restoreWorkspace();
        QVERIFY(report.skipped);
        QVERIFY(report.reason.contains("unusable"));
        QCOMPARE(c.workspace().tabs().size(), size_t(0));
        QCOMPARE(m_manager->loadWorkspaceState().value().value(), std::string("{ this is not json"));  // not destroyed
    }

    void emptyOrMissingWorkspaceIsSkipped() {
        WorkspaceController c;
        configure(c, m_manager.get());
        QVERIFY(c.restoreWorkspace().skipped);  // nothing stored
        QVERIFY(m_manager->saveWorkspaceState(toJson(WorkspaceSnapshot{})).ok());
        QVERIFY(c.restoreWorkspace().skipped);  // stored but empty
        WorkspaceController noDb;
        QVERIFY(noDb.restoreWorkspace().skipped);
    }

    void storedWorkspaceContainsNoSecrets() {
        const auto saved = m_manager->createSession(sshSaved("Secretive")).value();
        QVERIFY(m_manager->setSecret(saved.id, st::security::SecureString("ZXQ-WS-secret-91ab")).ok());
        WorkspaceController c;
        configure(c, m_manager.get());
        c.openSaved(QString::fromStdString(saved.id));
        QVERIFY(c.saveWorkspace());
        const std::string json = m_manager->loadWorkspaceState().value().value();
        QVERIFY(json.find("ZXQ-WS-secret-91ab") == std::string::npos);
        QVERIFY(json.find("password") == std::string::npos);
        QVERIFY(json.find(saved.id) != std::string::npos);  // only the id
        c.shutdown();
        c.destroyAllTerminals();
    }

    void closedTabsCanBeReopened() {
        const auto saved = m_manager->createSession(sshSaved("Reopen")).value();
        WorkspaceController c;
        configure(c, m_manager.get());
        c.openSaved(QString::fromStdString(saved.id));
        c.openLoopback();
        QVERIFY(!c.canReopenClosedTab());
        c.closeTab(c.workspace().tabs()[0]->id);
        QVERIFY(c.canReopenClosedTab());
        QCOMPARE(c.workspace().tabs().size(), size_t(1));
        QVERIFY(c.reopenClosedTab());
        QCOMPARE(c.workspace().tabs().size(), size_t(2));
        const auto reopened = c.workspace().tabs().back()->activePane;
        QCOMPARE(c.workspace().pane(reopened)->savedSessionId, saved.id);
        QVERIFY(!c.canReopenClosedTab());
        c.shutdown();
        c.destroyAllTerminals();
    }

    void renamingATabNeverRenamesTheSavedSession() {
        const auto saved = m_manager->createSession(sshSaved("Original name")).value();
        WorkspaceController c;
        WorkspaceView v(c);
        configure(c, m_manager.get());
        const auto pane = c.openSaved(QString::fromStdString(saved.id));
        const TabId tab = c.workspace().pane(*pane)->tab;
        c.renameTab(tab, QStringLiteral("Scratch"));
        QCOMPARE(v.tabWidget()->tabText(0), QStringLiteral("Scratch"));
        QCOMPARE(QString::fromStdString(m_manager->getSession(saved.id).value().name), QStringLiteral("Original name"));
        c.renameTab(tab, QString());
        QCOMPARE(v.tabWidget()->tabText(0), QStringLiteral("Original name"));
        c.shutdown();
        c.destroyAllTerminals();
    }

    // ------------------------------------------------------------- lifecycle

    void repeatedCreateSplitCloseSequencesLeaveNothingBehind() {
        WorkspaceController c;
        WorkspaceView v(c);
        v.resize(900, 500);
        v.show();
        for (int round = 0; round < 25; ++round) {
            const PaneId a = openLoop(c);
            const PaneId b = openLoop(c, Placement::NewPane);
            c.setNewPaneDirection(round % 2 ? SplitDirection::Horizontal : SplitDirection::Vertical);
            const PaneId d = openLoop(c, Placement::NewPane);
            QVERIFY(a && b && d);
            c.closePane(b);
            openLoop(c, Placement::NewPane);
            if (round % 5 == 0) QCoreApplication::processEvents();
            QVERIFY(!c.workspace().validate());
            c.closeTab(c.workspace().activeTabId());
            QCOMPARE(c.terminalCount(), int(c.workspace().paneCount()));
        }
        QCOMPARE(c.terminalCount(), 0);
        QCOMPARE(v.tabWidget()->count(), 0);
        QCoreApplication::processEvents();
        QCOMPARE(v.findChildren<PaneFrame*>().size(), 0);  // no stale frames survive
    }

    void realShellTabsSplitCloseCycle() {
        const auto shells = st::shell::discoverShells(st::shell::systemDiscoveryEnvironment());
        if (shells.empty()) QSKIP("no local shell available");
        WorkspaceController c;
        WorkspaceView v(c);
        v.resize(900, 500);
        v.show();
        configure(c, m_manager.get());
        for (int round = 0; round < 3; ++round) {
            QVERIFY(c.openLocal(QStringLiteral("cmd")));
            QVERIFY(c.splitActivePane(SplitDirection::Vertical));
            QVERIFY(c.splitActivePane(SplitDirection::Horizontal));
            const TabId tab = c.workspace().activeTabId();
            QCOMPARE(c.workspace().paneOrder(tab).size(), size_t(3));
            for (PaneId p : c.workspace().paneOrder(tab)) {
                QTRY_COMPARE_WITH_TIMEOUT(c.workspace().pane(p)->status, PaneStatus::Running, 15000);
            }
            c.closePane(c.workspace().activePane());
            c.closeTab(tab);
        }
        QCOMPARE(c.terminalCount(), 0);
    }

    void shutdownRejectsFurtherLaunchesAndIsIdempotent() {
        WorkspaceController c;
        openLoop(c);
        c.shutdown();
        c.shutdown();
        QSignalSpy errors(&c, &WorkspaceController::errorOccurred);
        QVERIFY(!c.openLoopback());
        QCOMPARE(errors.count(), 1);
        c.destroyAllTerminals();
        c.destroyAllTerminals();
        QCOMPARE(c.terminalCount(), 0);
    }

    void manyTabsStayConsistent() {
        WorkspaceController c;
        WorkspaceView v(c);
        v.resize(900, 500);
        v.show();
        for (int i = 0; i < 50; ++i) {
            QVERIFY(openLoop(c));
            if (i % 5 == 0) QVERIFY(openLoop(c, Placement::NewPane));
        }
        QCOMPARE(v.tabWidget()->count(), 50);
        QCOMPARE(c.terminalCount(), 60);
        for (int i = 0; i < 50; ++i) c.activateTabAt(i);
        QVERIFY(!c.workspace().validate());
        c.closeOtherTabs(c.workspace().tabs()[10]->id);
        QCOMPARE(v.tabWidget()->count(), 1);
        c.closeTabsToRight(c.workspace().tabs()[0]->id);
        QCOMPARE(v.tabWidget()->count(), 1);
    }

    void closeTabsToLeftAndCloseAll() {
        WorkspaceController c;
        for (int i = 0; i < 4; ++i) QVERIFY(openLoop(c));
        const auto keep = c.workspace().tabs()[2]->id;
        c.closeTabsToLeft(keep);
        QCOMPARE(c.workspace().tabs().size(), std::size_t(2));
        QCOMPARE(c.workspace().tabs()[0]->id, keep);
        c.closeAllTabs();
        QVERIFY(c.workspace().tabs().empty());
        QCOMPARE(c.terminalCount(), 0);
    }

    void broadcastRoutesKeyboardAndPasteExactlyOnce() {
        WorkspaceController c;
        const PaneId first = openLoop(c);
        const PaneId second = openLoop(c);
        const PaneId third = openLoop(c);
        QVERIFY(first && second && third);
        auto* firstSession = c.terminal(first)->session();
        auto* secondSession = c.terminal(second)->session();
        auto* thirdSession = c.terminal(third)->session();
        secondSession->feedNow("\x1b[?2004h");
        QSignalSpy firstOut(firstSession, &st::terminal::TerminalSession::outputReady);
        QSignalSpy secondOut(secondSession, &st::terminal::TerminalSession::outputReady);
        QSignalSpy thirdOut(thirdSession, &st::terminal::TerminalSession::outputReady);
        c.setBroadcastPanes({first, second});
        c.setBroadcastMode(BroadcastMode::SelectedPanes);
        c.routeKeyboardInput(first, QByteArray("ab"));
        c.routeKeyboardInput(first, QByteArray("\x03", 1));
        c.routePasteInput(first, QStringLiteral("pasted\ntext"));
        QCOMPARE(firstOut.count(), 3);
        QCOMPARE(secondOut.count(), 3);
        QCOMPARE(thirdOut.count(), 0);
        QCOMPARE(firstOut.at(0).at(0).toByteArray(), QByteArray("ab"));
        QCOMPARE(firstOut.at(1).at(0).toByteArray(), QByteArray("\x03", 1));
        QCOMPARE(firstOut.at(2).at(0).toByteArray(), QByteArray("pasted\rtext"));
        QCOMPARE(secondOut.at(0).at(0).toByteArray(), QByteArray("ab"));
        QCOMPARE(secondOut.at(1).at(0).toByteArray(), QByteArray("\x03", 1));
        QCOMPARE(secondOut.at(2).at(0).toByteArray(), QByteArray("\x1b[200~pasted\rtext\x1b[201~"));
    }

    void broadcastSkipsDisconnectedTargetsAndSuppressesSensitivePrompts() {
        WorkspaceController c;
        const PaneId source = openLoop(c);
        const PaneId target = openLoop(c);
        QVERIFY(source && target);
        QSignalSpy sourceOut(c.terminal(source)->session(), &st::terminal::TerminalSession::outputReady);
        QSignalSpy suppressed(&c, &WorkspaceController::broadcastInputSuppressed);
        c.terminal(target)->session()->feedNow("Password:");
        c.setBroadcastMode(BroadcastMode::EntireWorkspace);
        c.routeKeyboardInput(source, QByteArray("secret"));
        QCOMPARE(sourceOut.count(), 1);
        QCOMPARE(sourceOut.takeFirst().at(0).toByteArray(), QByteArray("secret"));
        QCOMPARE(suppressed.count(), 1);
        c.closePane(target);
        sourceOut.clear();
        c.routePasteInput(source, QStringLiteral("safe command"));
        QCOMPARE(sourceOut.count(), 1);
        QCOMPARE(sourceOut.first().at(0).toByteArray(), QByteArray("safe command"));
    }

    // Phase 11 review fix 2: once a pane shows a password prompt, everything typed into it stays secret until Enter,
    // Ctrl+C or Ctrl+D reaches it, whatever the server echoes (here: an asterisk per key, as sudo's pwfeedback does).
    // Broadcast stays suspended for that whole answer, not only for its first key.
    void broadcastStaysSuspendedUntilTheSecretAnswerEnds() {
        WorkspaceController c;
        const PaneId source = openLoop(c);
        const PaneId other = openLoop(c);
        QVERIFY(source && other);
        auto* sourceSession = c.terminal(source)->session();
        QSignalSpy sourceOut(sourceSession, &st::terminal::TerminalSession::outputReady);
        QSignalSpy otherOut(c.terminal(other)->session(), &st::terminal::TerminalSession::outputReady);
        c.setBroadcastMode(BroadcastMode::EntireWorkspace);
        for (const QByteArray& end : {QByteArray("\r"), QByteArray("\x03"), QByteArray("\x04")}) {
            sourceSession->feedNow("\r\n[sudo] password for me: ");
            sourceOut.clear();
            otherOut.clear();
            for (const char key : QByteArray("hunter2")) {
                c.routeKeyboardInput(source, QByteArray(1, key));
                QCoreApplication::processEvents();
                sourceSession->feedNow("*");  // the server's echo
            }
            c.routeKeyboardInput(source, end);
            QCOMPARE(sourceOut.count(), 8);
            QVERIFY2(otherOut.isEmpty(), qPrintable(QStringLiteral("%1 secret inputs were broadcast (end %2)")
                                                        .arg(otherOut.count()).arg(QString::fromLatin1(end.toHex()))));
            // After the end of the answer, input is broadcast again.
            sourceSession->feedNow("\r\n$ ");
            c.routeKeyboardInput(source, "ls");
            QCOMPARE(otherOut.count(), 1);
            QCOMPARE(otherOut.first().at(0).toByteArray(), QByteArray("ls"));
            c.routeKeyboardInput(source, "\x03");
        }
        // A paste at the prompt is secret too, and so is input after it until the answer ends.
        sourceSession->feedNow("\r\nPassword: ");
        otherOut.clear();
        c.routePasteInput(source, QStringLiteral("pasted-secret"));
        sourceSession->feedNow("*************");
        c.routeKeyboardInput(source, "x");
        c.routeKeyboardInput(source, "\r");
        QVERIFY(otherOut.isEmpty());
    }

    void broadcastDisabledAndActivePaneModes() {
        WorkspaceController c;
        const PaneId first = openLoop(c);
        const PaneId second = openLoop(c);
        const PaneId third = openLoop(c);
        QSignalSpy firstOut(c.terminal(first)->session(), &st::terminal::TerminalSession::outputReady);
        QSignalSpy secondOut(c.terminal(second)->session(), &st::terminal::TerminalSession::outputReady);
        QSignalSpy thirdOut(c.terminal(third)->session(), &st::terminal::TerminalSession::outputReady);
        c.routeKeyboardInput(first, QByteArray("one"));
        QCOMPARE(firstOut.count(), 1);
        QCOMPARE(secondOut.count(), 0);
        c.setBroadcastMode(BroadcastMode::ActivePane);
        c.routeKeyboardInput(first, QByteArray("two"));
        QCOMPARE(firstOut.count(), 1);
        QCOMPARE(secondOut.count(), 0);
        QCOMPARE(thirdOut.count(), 1);
        QCOMPARE(thirdOut.first().at(0).toByteArray(), QByteArray("two"));
        c.setBroadcastMode(BroadcastMode::EntireWorkspace);
        c.routeKeyboardInput(first, QByteArray("three"));
        QCOMPARE(firstOut.count(), 2);
        QCOMPARE(secondOut.count(), 1);
        QCOMPARE(thirdOut.count(), 2);
        QCOMPARE(firstOut.last().at(0).toByteArray(), QByteArray("three"));
        QCOMPARE(secondOut.last().at(0).toByteArray(), QByteArray("three"));
        QCOMPARE(thirdOut.last().at(0).toByteArray(), QByteArray("three"));
    }

    void broadcastScalesToFiftyTerminalsWithoutDuplicates() {
        WorkspaceController c;
        std::vector<PaneId> panes;
        std::vector<std::unique_ptr<QSignalSpy>> output;
        panes.reserve(50);
        output.reserve(50);
        for (int i = 0; i < 50; ++i) {
            const PaneId pane = openLoop(c);
            QVERIFY(pane != kNoId);
            panes.push_back(pane);
            output.push_back(std::make_unique<QSignalSpy>(c.terminal(pane)->session(),
                                                          &st::terminal::TerminalSession::outputReady));
        }
        c.setBroadcastMode(BroadcastMode::EntireWorkspace);
        QElapsedTimer timer;
        timer.start();
        c.routeKeyboardInput(panes.front(), QByteArray("single ordered broadcast"));
        QVERIFY(timer.elapsed() < 100);
        for (const auto& spy : output) {
            QCOMPARE(spy->count(), 1);
            QCOMPARE(spy->first().at(0).toByteArray(), QByteArray("single ordered broadcast"));
        }
    }

    void terminalViewKeyboardInputUsesWorkspaceBroadcastRouter() {
        WorkspaceController c;
        const PaneId first = openLoop(c);
        const PaneId second = openLoop(c);
        QSignalSpy firstOut(c.terminal(first)->session(), &st::terminal::TerminalSession::outputReady);
        QSignalSpy secondOut(c.terminal(second)->session(), &st::terminal::TerminalSession::outputReady);
        c.setBroadcastMode(BroadcastMode::EntireWorkspace);
        QKeyEvent press(QEvent::KeyPress, Qt::Key_A, Qt::NoModifier, QStringLiteral("a"));
        QCoreApplication::sendEvent(c.terminal(first)->view(), &press);
        QCOMPARE(firstOut.count(), 1);
        QCOMPARE(secondOut.count(), 1);
        QCOMPARE(firstOut.first().at(0).toByteArray(), QByteArray("a"));
        QCOMPARE(secondOut.first().at(0).toByteArray(), QByteArray("a"));
    }

    // -------------------------------------------------------------- shortcuts

    void shortcutsDoNotCollideWithTerminalKeys() {
        QList<QKeySequence> seen;
        for (const auto& d : actionDefs()) {
            for (const auto& k : d.keys) {
                QVERIFY2(!seen.contains(k), qPrintable(k.toString()));
                seen.push_back(k);
                if (d.installAsShortcut && !d.onlyWhenPaneEnded) {
                    QVERIFY2(!reservedTerminalKeys().contains(k), qPrintable(k.toString()));
                }
            }
        }
        QVERIFY(!seen.isEmpty());
    }

    void applicationChordsAreRecognisedAndTerminalKeysAreNot() {
        const auto press = [](Qt::Key key, Qt::KeyboardModifiers m) { return QKeyEvent(QEvent::ShortcutOverride, key, m); };
        QVERIFY(isApplicationChord(press(Qt::Key_T, Qt::ControlModifier | Qt::ShiftModifier), true));
        QVERIFY(isApplicationChord(press(Qt::Key_Tab, Qt::ControlModifier), true));
        QVERIFY(isApplicationChord(press(Qt::Key_F6, Qt::NoModifier), true));
        for (Qt::Key k : {Qt::Key_C, Qt::Key_D, Qt::Key_Z, Qt::Key_L, Qt::Key_R, Qt::Key_A, Qt::Key_E}) {
            QVERIFY2(!isApplicationChord(press(k, Qt::ControlModifier), true), "a Ctrl+letter belongs to the terminal");
        }
        QVERIFY(!isApplicationChord(press(Qt::Key_C, Qt::ControlModifier | Qt::ShiftModifier), true));  // copy: terminal view
        QVERIFY(!isApplicationChord(press(Qt::Key_V, Qt::ControlModifier | Qt::ShiftModifier), true));
        QVERIFY(isApplicationChord(press(Qt::Key_F, Qt::ControlModifier), true));  // explicit terminal search command
        QVERIFY(!isApplicationChord(press(Qt::Key_F1, Qt::NoModifier), true));
        QVERIFY(!isApplicationChord(press(Qt::Key_F, Qt::AltModifier), true));
        // Ctrl+W: terminal while the session lives, application once it ended
        QVERIFY(!isApplicationChord(press(Qt::Key_W, Qt::ControlModifier), true));
        QVERIFY(isApplicationChord(press(Qt::Key_W, Qt::ControlModifier), false));
    }

    // ------------------------------------------------------------ main window

    // Phase 11: the Demo menu and the demo terminal are diagnostics, shown only with --diagnostics; Help is the last
    // menu, also after the Sessions menu that appears with the session manager.
    void diagnosticsAreHiddenAndHelpIsLast() {
        st::app::Settings settings(m_dir.filePath("diag.ini"));
        MainWindow w(settings);
        w.setSessionManager(m_manager.get());
        auto titles = [&w] {
            QStringList out;
            for (QAction* a : w.menuBar()->actions()) {
                if (a->isVisible()) out << a->text().remove(QLatin1Char('&'));
            }
            return out;
        };
        QVERIFY(!w.diagnosticsVisible());
        QVERIFY(!titles().contains("Demo"));
        QCOMPARE(titles().last(), QString("Help"));
        QVERIFY(titles().contains("Sessions"));
        QStringList help;
        for (QAction* a : w.menuBar()->actions().last()->menu()->actions()) {
            if (!a->isSeparator()) help << a->text().remove(QLatin1Char('&'));
        }
        QVERIFY2(help.contains("About SecureTerminal") && help.contains("About Qt"), qPrintable(help.join('|')));
        w.setDiagnosticsVisible(true);
        QVERIFY(w.diagnosticsVisible());
        QVERIFY(titles().contains("Demo"));
        QCOMPARE(titles().last(), QString("Help"));
    }

    void mainWindowActionsDriveTheWorkspace() {
        const QString settingsPath = m_dir.filePath("settings.ini");
        st::app::Settings settings(settingsPath);
        MainWindow w(settings);
        w.controller().setDataDirectory(m_dir.path());
        w.show();
        QVERIFY(QTest::qWaitForWindowExposed(&w));
        auto& c = w.controller();
        w.openLoopbackDemo();
        w.openLoopbackDemo();
        QCOMPARE(w.tabCount(), 2);
        QVERIFY(w.action(ActionId::PreviousTab)->isEnabled());
        w.action(ActionId::PreviousTab)->trigger();
        QCOMPARE(c.workspace().activeTabId(), c.workspace().tabs()[0]->id);
        w.action(ActionId::NextTab)->trigger();
        QCOMPARE(c.workspace().activeTabId(), c.workspace().tabs()[1]->id);
        w.action(ActionId::MoveTabLeft)->trigger();
        QCOMPARE(c.workspace().tabs()[0]->id, c.workspace().activeTabId());
        // Ctrl+W (conditional) leaves a live session alone
        w.action(ActionId::CloseTabIfEnded)->trigger();
        QCOMPARE(w.tabCount(), 2);
        // reconnect is only offered where it makes sense
        QVERIFY(!w.action(ActionId::Reconnect)->isEnabled());
        w.action(ActionId::CloseTab)->trigger();
        QCOMPARE(w.tabCount(), 1);
        QVERIFY(w.action(ActionId::ReopenTab)->isEnabled() == c.canReopenClosedTab());
        w.action(ActionId::ClosePane)->trigger();
        QCOMPARE(w.tabCount(), 0);
        QVERIFY(!w.action(ActionId::CloseTab)->isEnabled());
        QVERIFY(w.close());
    }

    void mainWindowSplitAndShortcutsWithRealShell() {
        const auto shells = st::shell::discoverShells(st::shell::systemDiscoveryEnvironment());
        if (shells.empty()) QSKIP("no local shell available");
        st::app::Settings settings(m_dir.filePath("settings2.ini"));
        MainWindow w(settings);
        w.show();
        QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.action(ActionId::NewTab)->trigger();
        QCOMPARE(w.tabCount(), 1);
        w.action(ActionId::SplitVertical)->trigger();
        w.action(ActionId::SplitHorizontal)->trigger();
        const auto& ws = w.controller().workspace();
        QCOMPARE(ws.paneOrder(ws.activeTabId()).size(), size_t(3));
        w.action(ActionId::FocusPreviousPane)->trigger();
        w.action(ActionId::ClosePane)->trigger();
        QCOMPARE(ws.paneOrder(ws.activeTabId()).size(), size_t(2));
        QVERIFY(w.close());  // shutdown with live shells must be quick
        QCOMPARE(w.controller().terminalCount(), 0);
    }
};

QTEST_MAIN(WorkspaceUiTest)
#include "test_workspace_ui.moc"
