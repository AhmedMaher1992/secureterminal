// Phase 15 part 3: named snapshots, auto sessions, the connect bar, recent connections and the notification area
// (docs/workspace/startup.md).
#include <QAbstractItemView>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCompleter>
#include <QElapsedTimer>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QSignalSpy>
#include <QStatusBar>
#include <QTreeView>
#include <QTreeWidget>
#include <QtTest>
#include <algorithm>
#include <filesystem>
#include <winsock2.h>
#include <ws2tcpip.h>

#include "app/Settings.h"
#include "common/Logger.h"
#include "conn_fixture.h"
#include "security/InMemoryCredentialStore.h"
#include "slow_disk.h"
#include "sessions/SessionManager.h"
#include "ssh/SshUri.h"
#include "terminal/TerminalSession.h"
#include "terminal/TerminalTransport.h"
#include "thread_cpu.h"
#include "ui/ActiveTerminal.h"
#include "ui/AutoStartDialog.h"
#include "ui/ConnectBar.h"
#include "ui/MainWindow.h"
#include "ui/SessionBrowser.h"
#include "ui/SnapshotDialogs.h"
#include "ui/SshDialogs.h"
#include "ui/TrayController.h"
#include "ui/WindowManager.h"
#include "ui/WorkspaceController.h"
#include "ui/terminal/TerminalView.h"
#include "workspace/WorkspaceState.h"

using namespace st::ui;
using namespace st::workspace;
using st::sessions::AutoStartItem;
using st::sessions::Protocol;
using st::sessions::RecentTarget;
using st::sessions::SavedSession;
using st::sessions::SessionManager;

namespace {

// Accepts TCP connections (kernel backlog) and never says a word: an SSH client stays in its connecting state.
class SilentListener {
public:
    SilentListener() {
        WSADATA data;
        WSAStartup(MAKEWORD(2, 2), &data);
        m_socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (::bind(m_socket, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0 && ::listen(m_socket, 32) == 0) {
            int len = sizeof addr;
            ::getsockname(m_socket, reinterpret_cast<sockaddr*>(&addr), &len);
            m_port = ntohs(addr.sin_port);
        }
    }
    ~SilentListener() {
        ::closesocket(m_socket);
        WSACleanup();
    }
    [[nodiscard]] int port() const { return m_port; }

private:
    SOCKET m_socket = INVALID_SOCKET;
    int m_port = 0;
};

SavedSession ssh(const std::string& name, int port = 1) {
    SavedSession s;
    s.name = name;
    s.protocol = Protocol::Ssh;
    s.ssh.host = "127.0.0.1";
    s.ssh.port = port;
    s.ssh.username = "tester";
    return s;
}
SavedSession raw(const std::string& name, int port) {
    SavedSession s;
    s.name = name;
    s.protocol = Protocol::RawTcp;
    s.raw.host = "127.0.0.1";
    s.raw.port = port;
    return s;
}

QStringList texts(const QMenu* menu) {
    QStringList out;
    for (const QAction* a : menu->actions()) {
        if (!a->isSeparator()) out << a->text();
    }
    return out;
}

}  // namespace

class StartupUiTest : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    std::unique_ptr<st::app::Settings> m_settings;
    std::shared_ptr<st::security::InMemoryCredentialStore> m_store;
    std::unique_ptr<SessionManager> m_manager;
    std::unique_ptr<MainWindow> m_window;
    int m_counter = 0;

    WorkspaceController& c() { return m_window->controller(); }
    const Workspace& ws() { return c().workspace(); }
    void open() {
        m_window = std::make_unique<MainWindow>(*m_settings);
        m_window->setDataDirectory(m_dir.path());
        m_window->setSessionManager(m_manager.get());
        m_window->resize(1000, 600);
        m_window->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
    }
    QString create(const SavedSession& s) {
        auto r = m_manager->createSession(s);
        return r.ok() ? QString::fromStdString(r.value().id) : QString();
    }
    void useOptions(const std::function<void(st::app::UiOptions&)>& change) {
        OptionsDialog::Values v;
        v.ui = m_settings->uiOptions();
        change(v.ui);
        m_window->applyOptions(v);
    }
    SnapshotSource source() {
        return [this](bool) {
            const auto all = c().snapshotWorkspace();
            return SnapshotContent{toJson(all), static_cast<int>(all.windows.size()), all.tabCount(), all.tabCount(), 0};
        };
    }

private slots:
    void initTestCase() { QVERIFY(slowdisk::install()); }
    void init() {
        const QString n = QString::number(++m_counter);
        m_settings = std::make_unique<st::app::Settings>(m_dir.filePath(n + QStringLiteral(".ini")));
        m_store = std::make_shared<st::security::InMemoryCredentialStore>();
        auto opened = SessionManager::open(std::filesystem::path(m_dir.filePath(n + QStringLiteral(".db")).toStdWString()), m_store);
        QVERIFY2(opened.ok(), opened.ok() ? "" : opened.error().message.c_str());
        m_manager = std::move(opened).value();
        open();
    }
    void cleanup() {
        m_window.reset();
        TrayController::setAvailableForTesting(std::nullopt);
        QApplication::setQuitOnLastWindowClosed(true);
        m_manager.reset();
        m_settings.reset();
    }

    // --------------------------------------------------------------------------------------- snapshots

    void aSnapshotBringsBackWindowsTabsAndSplits() {
        const QString a = create(ssh("alpha")), b = create(ssh("beta"));
        m_window->openSavedSession(a);
        c().setNewPaneDirection(SplitDirection::Horizontal);
        m_window->openSavedSession(b, Placement::NewPane);
        const TabId first = ws().activeTabId();
        c().setSplitRatio(first, ws().tab(first)->root->id, 0.3);
        c().renameTab(first, QStringLiteral("pair"));
        MainWindow* second = m_window->app().newWindow();
        second->openSavedSession(b);
        c().openLoopback();  // cannot be brought back

        SaveSnapshotDialog save(*m_manager, [this](bool) {
            const auto all = c().snapshotWorkspace();
            return SnapshotContent{toJson(all), static_cast<int>(all.windows.size()), all.tabCount(), 3, 1};
        }, true);
        save.nameEdit()->setText(QStringLiteral("  morning  "));
        QVERIFY2(save.summary()->text().contains(QStringLiteral("left out")), qPrintable(save.summary()->text()));
        save.accept();
        QCOMPARE(save.result(), static_cast<int>(QDialog::Accepted));
        QCOMPARE(save.saved().name, std::string("morning"));

        // Opened on demand, next to what is open now.
        c().closeWindow(second->windowId());
        c().closeAllTabs(m_window->windowId());
        c().openLoopback();
        const auto report = m_window->openSnapshot(QString::fromStdString(save.saved().id));
        QCOMPARE(report.windows, 2);
        QCOMPARE(report.tabs, 2);
        QCOMPARE(report.panes, 3);
        QCOMPARE(m_window->app().windows().size(), size_t(3));  // the first window had a tab, so both got their own
        QCOMPARE(ws().windowTabs(m_window->windowId()).size(), size_t(1));
        const TabId pair = ws().windowTabs(ws().windows()[1].id).front();
        QCOMPARE(c().tabTitle(pair), QStringLiteral("pair"));
        QCOMPARE(ws().tab(pair)->root->ratio, 0.3);
        QCOMPARE(ws().tab(pair)->root->direction, SplitDirection::Horizontal);
        QVERIFY(!ws().validate());
    }

    // The real content function of the window: all windows, or only this one; Quick Connect panes are counted as left out.
    void theSaveDialogCountsWhatIsLeftOut() {
        m_window->openSavedSession(create(ssh("alpha")));
        MainWindow* second = m_window->app().newWindow();
        c().openLoopback();  // a window with nothing to keep
        MainWindow* third = m_window->app().newWindow();
        third->openSavedSession(create(ssh("beta")));
        const auto run = [](MainWindow* w, const std::function<void(SaveSnapshotDialog&)>& check) {
            bool seen = false;
            QTimer::singleShot(0, w, [&] {
                auto* d = qobject_cast<SaveSnapshotDialog*>(QApplication::activeModalWidget());
                QVERIFY(d != nullptr);
                check(*d);
                seen = true;
                d->reject();
            });
            w->saveSnapshot();
            QVERIFY(seen);
        };
        run(m_window.get(), [](SaveSnapshotDialog& d) {
            QVERIFY(d.summary()->text().contains(QStringLiteral("2 window")));
            QVERIFY(d.summary()->text().contains(QStringLiteral("1 Quick Connect pane")));
            d.thisWindowCheck()->setChecked(true);
            QVERIFY(d.summary()->text().contains(QStringLiteral("1 window")) && !d.summary()->text().contains(QStringLiteral("left out")));
        });
        run(third, [this](SaveSnapshotDialog& d) {
            d.thisWindowCheck()->setChecked(true);
            d.nameEdit()->setText(QStringLiteral("only third"));
            d.accept();
            const auto parsed = workspaceFromJson(d.saved().json);
            QVERIFY(parsed && parsed->windows.size() == 1 && parsed->tabCount() == 1);
            QCOMPARE(m_manager->getSession(parsed->windows[0].tabs[0].root->pane.savedSessionId).value().name, std::string("beta"));
        });
        run(second, [](SaveSnapshotDialog& d) {
            d.thisWindowCheck()->setChecked(true);
            QVERIFY(d.summary()->text().contains(QStringLiteral("Nothing that is open")));
        });
    }

    void snapshotsHoldNoSecretAndNoTerminalContent() {
        const QString id = create(ssh("with secret"));
        QVERIFY(m_manager->setSecret(id.toStdString(), st::security::SecureString("SNAP-SECRET-77")).ok());
        m_window->openSavedSession(id);
        c().activeTerminal()->note(QStringLiteral("TERMINAL-CONTENT-88"), 33);
        QTRY_VERIFY(c().activeTerminal()->view()->visibleText().contains(QStringLiteral("TERMINAL-CONTENT-88")));
        const std::string json = toJson(c().snapshotWorkspace());
        const std::string ref = m_manager->getSession(id.toStdString()).value().credentialRef.value();
        QVERIFY(json.find(id.toStdString()) != std::string::npos);  // the search works
        for (const std::string& forbidden : {std::string("SNAP-SECRET-77"), std::string("TERMINAL-CONTENT-88"), ref, std::string("127.0.0.1")}) {
            QVERIFY2(json.find(forbidden) == std::string::npos, forbidden.c_str());
        }
        // What reached the disk: the database with its journal.
        QVERIFY(m_manager->saveSnapshot("s", json).ok());
        for (const char* suffix : {"", "-wal"}) {
            QFile f(QString::fromStdWString(m_manager->databasePath().wstring()) + QLatin1String(suffix));
            if (!f.open(QIODevice::ReadOnly)) continue;
            const QByteArray bytes = f.readAll();
            QVERIFY(!bytes.contains("SNAP-SECRET-77") && !bytes.contains("TERMINAL-CONTENT-88"));
        }
    }

    void managingSnapshots() {
        m_window->openSavedSession(create(ssh("alpha")));
        const std::string json = toJson(c().snapshotWorkspace());
        const auto one = m_manager->saveSnapshot("One", json).value();
        const auto two = m_manager->saveSnapshot("two", json).value();
        // Names are unique without regard to case; an empty one is refused.
        QCOMPARE(m_manager->saveSnapshot("ONE", json).error().code, st::sessions::ErrorCode::Duplicate);
        QVERIFY(!m_manager->saveSnapshot("   ", json).ok());
        QVERIFY(!m_manager->saveSnapshot("big", std::string(st::sessions::kMaxSnapshotBytes + 1, 'x')).ok());
        QCOMPARE(m_manager->saveSnapshot("ONE", json, true).value().id, one.id);

        SnapshotManagerDialog d(*m_manager, source());
        QCOMPARE(d.list()->count(), 2);
        d.list()->setCurrentRow(1);  // two
        d.askName = [](const QString&) { return std::optional(QStringLiteral("one")); };
        d.renameSelected();
        QCOMPARE(m_manager->getSnapshot(two.id).value().name, std::string("two"));  // refused: the name is taken
        d.askName = [](const QString&) { return std::optional(QStringLiteral("Evening")); };
        d.renameSelected();
        QCOMPARE(m_manager->getSnapshot(two.id).value().name, std::string("Evening"));
        QCOMPARE(d.list()->currentItem()->text(), QStringLiteral("Evening"));
        d.confirm = [](const QString&) { return false; };
        d.deleteSelected();
        QCOMPARE(d.list()->count(), 2);
        d.confirm = [](const QString&) { return true; };
        m_window->openSavedSession(create(ssh("beta")));
        d.replaceSelected();
        QCOMPARE(workspaceFromJson(m_manager->getSnapshot(two.id).value().json)->tabCount(), 2);
        d.deleteSelected();
        QCOMPARE(d.list()->count(), 1);
        d.openSelected();
        QCOMPARE(d.chosen(), QString::fromStdString(one.id));
        // The menu lists them.
        emit m_window->snapshotMenu()->aboutToShow();
        QCOMPARE(texts(m_window->snapshotMenu()), QStringList{QStringLiteral("ONE")});
        // A damaged one (edited outside the application) is reported, nothing opens.
        const auto bad = m_manager->saveSnapshot("bad", "{\"version\":2,\"windows\":[{\"tabs\":[{}]}]}").value();
        const auto tabs = ws().tabs().size();
        QVERIFY(m_window->openSnapshot(QString::fromStdString(bad.id)).skipped);
        QCOMPARE(ws().tabs().size(), tabs);
    }

    // P2: 3 windows, 20 tabs, 40 panes.
    void aLargeSnapshotIsFast() {
        const QString id = create(raw("r", 1));
        const auto fill = [&](int tabs) {
            for (int i = 0; i < tabs; ++i) {
                c().openLocal(QStringLiteral("C:\\missing\\nothing.exe"), Placement::NewTab, {}, true);  // a pane without a process
                c().openLocal(QStringLiteral("C:\\missing\\nothing.exe"), Placement::NewPane, {}, true);
            }
        };
        fill(8);
        (void)m_window->app().newWindow();
        fill(6);
        (void)m_window->app().newWindow();
        fill(6);
        QCOMPARE(ws().paneCount(), size_t(40));
        QElapsedTimer t;
        t.start();
        const auto saved = m_manager->saveSnapshot("large", toJson(c().snapshotWorkspace()));
        const double save = static_cast<double>(t.nsecsElapsed()) / 1e6;
        QVERIFY(saved.ok());
        for (MainWindow* w : m_window->app().windows()) {
            if (w != m_window.get()) c().closeWindow(w->windowId());
        }
        c().closeAllTabs(m_window->windowId());
        c().setLaunchPolicy({4, 100000, 3000});  // the launches themselves are not part of the measurement
        t.restart();
        const auto report = m_window->openSnapshot(QString::fromStdString(saved.value().id));
        const double opened = static_cast<double>(t.nsecsElapsed()) / 1e6;
        QCOMPARE(report.windows, 3);
        QCOMPARE(report.tabs, 20);
        QCOMPARE(report.panes, 40);
        qInfo("snapshot of 3 windows, 20 tabs, 40 panes: saved in %.1f ms, opened in %.1f ms", save, opened);
#ifdef NDEBUG
        QVERIFY2(save <= 200.0 && opened <= 200.0, qPrintable(QStringLiteral("%1 / %2").arg(save).arg(opened)));
#endif
    }

    // On a disk that needs 300 ms to store something (GitHub's runner took up to 634 ms): what the program writes on its own
    // while sessions open, when a session was last used and which tabs are open, does not stop the window.
    void aSlowDiskDoesNotStopTheWindow() {
        conntest::ParallelPeer peer([](int, conntest::net::SocketHandle s, conntest::ParallelPeer& p) {
            conntest::MultiPeer::sendAll(s, "welcome\r\n");
            p.echo(s);
        });
        std::vector<AutoStartItem> items;
        for (int i = 0; i < 4; ++i) items.push_back({AutoStartItem::Kind::Session, create(raw("slow disk " + std::to_string(i), peer.port())).toStdString()});
        QVERIFY(m_manager->setAutoStart(items).ok());
        slowdisk::Delay delay(300);
        const int before = slowdisk::g_waits;
        qint64 longestGap = 0;
        QElapsedTimer gap;
        QTimer beat;
        beat.setInterval(10);
        connect(&beat, &QTimer::timeout, this, [&] { longestGap = std::max(longestGap, gap.restart()); });
        gap.start();
        beat.start();
        QCOMPARE(m_window->openAutoSessions().sessions, 4);
        const auto running = [&] {
            int n = 0;
            for (const auto& tab : ws().tabs()) n += ws().tabStatus(tab->id) == PaneStatus::Running ? 1 : 0;
            return n;
        };
        QTRY_COMPARE_WITH_TIMEOUT(running(), 4, 12000);
        // A typed address is noted in the recent connections, and the tabs that are open are stored after a moment.
        st::conn::RawTcpConfig config;
        config.endpoint.host = "127.0.0.1";
        config.endpoint.port = static_cast<std::uint16_t>(peer.port());
        QVERIFY(c().openRawTcp(config));
        QTRY_VERIFY(!m_manager->recentTargets().value().empty());
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            const auto stored = m_manager->loadWorkspaceState();
            return stored.ok() && stored.value() && stored.value()->find("slow disk 3") != std::string::npos;
        }(), 10000);
        beat.stop();
        qInfo("slow disk: %d waits, longest gap %lld ms", slowdisk::g_waits - before, longestGap);
        QCOMPARE(slowdisk::g_waits - before, 0);
        // What a person saves is stored for certain before the program says so.
        QVERIFY(!create(raw("by hand", 9)).isEmpty());
        QVERIFY(slowdisk::g_waits > before);
    }

    // ------------------------------------------------------------------------------------ auto sessions

    // P1: four hosts that accept the connection and then say nothing, opened before four that work. The working ones are
    // connected soon, and the window never stops reacting.
    void deadHostsDoNotHoldUpTheOthers() {
        SilentListener silent;
        conntest::ParallelPeer peer([](int, conntest::net::SocketHandle s, conntest::ParallelPeer& p) {
            conntest::MultiPeer::sendAll(s, "welcome\r\n");
            p.echo(s);
        });
        std::vector<AutoStartItem> items;
        for (int i = 0; i < 4; ++i) items.push_back({AutoStartItem::Kind::Session, create(ssh("dead " + std::to_string(i), silent.port())).toStdString()});
        for (int i = 0; i < 4; ++i) items.push_back({AutoStartItem::Kind::Session, create(raw("good " + std::to_string(i), peer.port())).toStdString()});
        items.push_back({AutoStartItem::Kind::Session, create(ssh("refused", conntest::closedPort())).toStdString()});
        QVERIFY(m_manager->setAutoStart(items).ok());

        qint64 longestGap = 0, computed = 0, at = 0, cpu = testcpu::threadMs();
        QElapsedTimer gap;
        QElapsedTimer t;
        QTimer beat;
        beat.setInterval(10);
        connect(&beat, &QTimer::timeout, this, [&] {
            const qint64 wall = gap.restart(), now = testcpu::threadMs();
            if (wall > longestGap) {
                longestGap = wall;
                computed = now - cpu;
                at = t.elapsed();
            }
            cpu = now;
        });
        gap.start();
        beat.start();
        t.start();
        const auto report = m_window->openAutoSessions();
        const qint64 opened = t.elapsed();
        QCOMPARE(report.sessions, 9);
        QCOMPARE(m_window->tabCount(), 9);  // every tab is there at once
        const auto running = [&] {
            int n = 0;
            for (const auto& tab : ws().tabs()) n += ws().tabStatus(tab->id) == PaneStatus::Running ? 1 : 0;
            return n;
        };
        QTRY_COMPARE_WITH_TIMEOUT(running(), 4, 12000);
        const qint64 connected = t.elapsed();
        beat.stop();
        qInfo("4 working sessions connected after %lld ms next to 4 silent hosts; longest gap of the event loop %lld ms", connected, longestGap);
        qInfo("that gap ended after %lld ms and has %lld ms of computing in it; opening the tabs took %lld ms", at, computed, opened);
        QVERIFY2(connected <= 6000, qPrintable(QString::number(connected)));
#ifdef NDEBUG
        QVERIFY2(longestGap <= 250, qPrintable(QString::number(longestGap)));
#endif
        // The refused one failed on its own; the silent ones are still trying.
        // (Windows reports a refusal only after about two seconds, so it is waited for before the others are counted.)
        const auto count = [&](auto matches) {
            return std::ranges::count_if(ws().tabs(), [&](const auto& tab) { return matches(ws().tabStatus(tab->id)); });
        };
        QTRY_COMPARE_WITH_TIMEOUT(count([](PaneStatus s) { return s == PaneStatus::Failed; }), 1, 10000);
        QCOMPARE(count([](PaneStatus s) { return isConnecting(s); }), 4);
    }

    void foldersOpenEverythingBelowThemOnce() {
        const auto top = m_manager->createFolder("top", std::nullopt).value().id;
        const auto inner = m_manager->createFolder("inner", top).value().id;
        auto a = ssh("a"), b = ssh("b"), off = ssh("disabled");
        a.folderId = top;
        b.folderId = inner;
        off.folderId = inner;
        off.enabled = false;
        const std::string idA = create(a).toStdString();
        create(b);
        create(off);
        const std::string outside = create(ssh("outside")).toStdString();
        // The folder and one of its sessions: that session opens once.
        QVERIFY(m_manager->setAutoStart({{AutoStartItem::Kind::Folder, top}, {AutoStartItem::Kind::Session, idA}}).ok());
        // Already open (a restored workspace had it): not opened a second time, and its tab stays in front.
        m_window->openSavedSession(QString::fromStdString(outside));
        const TabId front = ws().activeTabId();
        auto report = m_window->openAutoSessions();
        QCOMPARE(report.sessions, 2);
        QCOMPARE(report.alreadyOpen, 1);
        QCOMPARE(ws().activeTabId(), front);
        report = m_window->openAutoSessions();
        QCOMPARE(report.sessions, 0);
        QCOMPARE(m_window->tabCount(), 3);
        // Deleting what the list refers to removes the entries.
        QVERIFY(m_manager->deleteFolder(top, st::sessions::FolderDeleteMode::DeleteContents).ok());
        QVERIFY(m_manager->autoStart().value().empty());
    }

    void theListIsCheckedBeforeItIsStored() {
        const std::string a = create(ssh("a")).toStdString();
        const std::string s1 = m_manager->saveSnapshot("1", "{}").value().id, s2 = m_manager->saveSnapshot("2", "{}").value().id;
        using K = AutoStartItem::Kind;
        QVERIFY(!m_manager->setAutoStart({{K::Session, a}, {K::Session, a}}).ok());
        QVERIFY(!m_manager->setAutoStart({{K::Snapshot, s1}, {K::Snapshot, s2}}).ok());
        QVERIFY(!m_manager->setAutoStart({{K::Session, st::sessions::newId()}}).ok());
        QVERIFY(m_manager->autoStart().value().empty());
        const std::vector<AutoStartItem> good = {{K::Snapshot, s2}, {K::Session, a}};
        QVERIFY(m_manager->setAutoStart(good).ok());
        QCOMPARE(m_manager->autoStart().value().size(), size_t(2));
        QVERIFY(m_manager->autoStart().value() == good);
        QVERIFY(m_manager->deleteSnapshot(s2).ok());
        QVERIFY(m_manager->deleteSession(a).ok());
        QVERIFY(m_manager->autoStart().value().empty());
    }

    void choosingAutoSessions() {
        const auto folder = m_manager->createFolder("Lab", std::nullopt).value().id;
        auto a = ssh("a");
        a.folderId = folder;
        const QString idA = create(a), idB = create(ssh("b"));
        m_window->openSavedSession(idB);
        const auto snapshot = m_manager->saveSnapshot("evening", toJson(c().snapshotWorkspace())).value().id;
        AutoStartDialog d(*m_manager);
        QCOMPARE(d.tree()->topLevelItemCount(), 2);
        QCOMPARE(d.tree()->topLevelItem(0)->childCount(), 1);
        d.tree()->topLevelItem(0)->setCheckState(0, Qt::Checked);
        d.tree()->topLevelItem(1)->setCheckState(0, Qt::Checked);
        d.snapshotBox()->setCurrentIndex(1);
        d.accept();
        const auto items = m_manager->autoStart().value();
        QCOMPARE(items.size(), size_t(3));
        QVERIFY(std::find(items.begin(), items.end(), AutoStartItem{AutoStartItem::Kind::Snapshot, snapshot}) != items.end());
        AutoStartDialog again(*m_manager);
        QVERIFY(again.items() == items);
        // The same from the context menu of the Sessions panel.
        auto* browser = m_window->sessionBrowser();
        browser->reload();
        browser->view()->setCurrentIndex(browser->model()->indexOf(idB.toStdString()));
        QVERIFY(browser->selectedOpensAtStart());
        browser->setSelectedOpensAtStart(false);
        QVERIFY(!browser->selectedOpensAtStart());
        browser->view()->setCurrentIndex(browser->model()->indexOf(idA.toStdString()));
        browser->setSelectedOpensAtStart(true);
        QCOMPARE(m_manager->autoStart().value().size(), size_t(3));
        // And all of it opens: the folder's session, the single one (once) and the snapshot in its own window.
        c().closeAllTabs(m_window->windowId());
        const auto report = m_window->openAutoSessions();
        QCOMPARE(report.sessions, 1);
        QVERIFY(report.snapshot);
        QCOMPARE(m_window->app().windows().size(), size_t(2));
    }

    // ------------------------------------------------------------------------------------- connect bar

    void connectTargets_data() {
        QTest::addColumn<QString>("text");
        QTest::addColumn<QString>("expected");  // user|host|port, or the beginning of the reason
        QTest::newRow("host") << "web-1" << "|web-1|22";
        QTest::newRow("host:port") << "web-1.example.org:2222" << "|web-1.example.org|2222";
        QTest::newRow("user") << "  deploy@10.0.4.11  " << "deploy|10.0.4.11|22";
        QTest::newRow("user and port") << "deploy@web:2200" << "deploy|web|2200";
        QTest::newRow("ssh uri") << "ssh://deploy@web:2200/" << "deploy|web|2200";
        QTest::newRow("uri in capitals") << "SSH://web" << "|web|22";
        QTest::newRow("ipv6") << "root@[2001:db8::7]:22" << "root|2001:db8::7|22";
        QTest::newRow("bare ipv6") << "2001:db8::7" << "!IPv6 addresses must be enclosed";
        QTest::newRow("empty") << "   " << "!Enter";
        QTest::newRow("password") << "deploy:hunter2@web" << "!Passwords";
        QTest::newRow("password in uri") << "ssh://deploy:hunter2@web" << "!Passwords";
        QTest::newRow("command") << "web rm -rf /" << "!Not a host";
        QTest::newRow("ssh command line") << "ssh deploy@web" << "!Not a host";
        QTest::newRow("option") << "-oProxyCommand=calc" << "!Invalid host";
        QTest::newRow("option as user") << "-oProxyCommand=calc@web" << "!Invalid user";
        QTest::newRow("path") << "web/../etc" << "!Paths";
        QTest::newRow("other scheme") << "telnet://web" << "!Only ssh://";
        QTest::newRow("javascript") << "javascript:alert(1)" << "!Invalid";
        QTest::newRow("shell characters") << "web;calc" << "!Invalid host";
        QTest::newRow("port 0") << "web:0" << "!Port out of range";
        QTest::newRow("port text") << "web:ssh" << "!Invalid port";
        QTest::newRow("newline") << "web\nrm" << "!";
        QTest::newRow("very long") << QString(5000, QLatin1Char('a')) << "!The address is too long";
    }
    void connectTargets() {
        QFETCH(QString, text);
        QFETCH(QString, expected);
        const auto parsed = st::ssh::parseConnectTarget(text.toStdString());
        if (const auto* e = std::get_if<st::ssh::SshUriError>(&parsed)) {
            QVERIFY2(expected.startsWith(QLatin1Char('!')), e->message.c_str());
            QVERIFY2(QString::fromStdString(e->message).startsWith(expected.mid(1)), e->message.c_str());
            QVERIFY(!QString::fromStdString(e->message).contains(QStringLiteral("hunter2")));
            return;
        }
        const auto& u = std::get<st::ssh::SshUri>(parsed);
        QCOMPARE(QStringLiteral("%1|%2|%3").arg(QString::fromStdString(u.username.value_or("")), QString::fromStdString(u.host)).arg(u.port), expected);
    }

    // Found in the gallery: at 160 pixels an ordinary address was cut off at both ends.
    void theConnectBarShowsAWholeAddress() {
        const QString address = QStringLiteral("deploy@app-server.example.com:2222");
        for (const int width : {1000, 1400}) {
            m_window->resize(width, 600);
            QTest::qWait(50);
            QLineEdit* field = m_window->connectBar()->field();
            QVERIFY2(field->isVisible(), qPrintable(QString::number(width)));
            field->setText(address);
            field->setCursorPosition(0);
            const int room = field->width() - 2 * field->fontMetrics().height();  // margins and the clear button
            QVERIFY2(room >= field->fontMetrics().horizontalAdvance(address), qPrintable(QStringLiteral("%1 px in a window of %2").arg(field->width()).arg(width)));
            field->clear();
        }
    }

    void theConnectBarOpensSessionsAndHosts() {
        ConnectBar* bar = m_window->connectBar();
        QVERIFY(bar != nullptr && bar->isVisible());
        const QString id = create(ssh("web-1"));
        // A saved session's name wins over a host of that name.
        bar->field()->setText(QStringLiteral("WEB-1"));
        bar->submit();
        QCOMPARE(ws().pane(ws().activePane())->savedSessionId, id.toStdString());
        QVERIFY(bar->field()->text().isEmpty());
        // user@host:port connects at once, unsaved.
        const auto dead = conntest::closedPort();
        bar->field()->setText(QStringLiteral("tester@127.0.0.1:%1").arg(dead));
        bar->submit();
        const auto config = c().unsavedSshConfig(ws().activePane());
        QVERIFY(config && config->username == "tester" && config->port == dead);
        QCOMPARE(m_manager->listSessions().value().size(), size_t(1));
        // Without a user name the Quick Connect dialog opens, filled in.
        QString host;
        int tabs = m_window->tabCount();
        QTimer::singleShot(0, this, [&] {
            auto* d = qobject_cast<QuickConnectDialog*>(QApplication::activeModalWidget());
            QVERIFY(d != nullptr);
            for (auto* e : d->findChildren<QLineEdit*>()) {
                if (e->text() == QStringLiteral("somewhere")) host = e->text();
            }
            d->reject();
        });
        bar->field()->setText(QStringLiteral("somewhere:2022"));
        bar->submit();
        QCOMPARE(host, QStringLiteral("somewhere"));
        QCOMPARE(m_window->tabCount(), tabs);
        // Refused: the reason is shown, the password appears neither in it nor in the log, and nothing is remembered.
        const QString logFile = m_dir.filePath(QStringLiteral("bar.log"));
        st::log::LoggerOptions log;
        log.file = logFile.toStdString();
        log.level = st::log::Level::Trace;
        QVERIFY(st::log::logger().start(std::move(log)));
        QSignalSpy refused(bar, &ConnectBar::refused);
        bar->field()->setText(QStringLiteral("root:PASSW-55@web"));
        bar->submit();
        st::log::logger().stop();
        QCOMPARE(refused.count(), 1);
        QVERIFY(!refused[0][0].toString().contains(QStringLiteral("PASSW-55")));
        QVERIFY(m_window->statusBar()->currentMessage().contains(QStringLiteral("not accepted")));
        QFile f(logFile);
        if (f.open(QIODevice::ReadOnly)) QVERIFY(!f.readAll().contains("PASSW-55"));
        QCOMPARE(m_window->tabCount(), tabs);
        QVERIFY(m_manager->recentTargets().value().empty());
        // Two sessions of one name in different folders: choose.
        auto twin = ssh("web-1");
        twin.folderId = m_manager->createFolder("other", std::nullopt).value().id;
        create(twin);
        bar->field()->setText(QStringLiteral("web-1"));
        bar->submit();
        QCOMPARE(refused.count(), 2);
        QCOMPARE(m_window->tabCount(), tabs);
        bar->completer()->popup()->hide();
    }

    void completionOffersSessionsAndRecentHosts() {
        auto s = ssh("database primary");
        s.folderId = m_manager->createFolder("Production", std::nullopt).value().id;
        const QString id = create(s);
        QVERIFY(m_manager->recordRecentTarget({Protocol::Ssh, "recent.example.org", 2222, "alice", 0}).ok());
        ConnectBar* bar = m_window->connectBar();
        m_window->activateWindow();
        bar->focusField();
        QTRY_VERIFY(bar->field()->hasFocus());
        QTest::keyClicks(bar->field(), QStringLiteral("product"));  // the folder's name finds it, too
        QCOMPARE(bar->completer()->completionCount(), 1);
        QVERIFY(bar->completer()->currentCompletion().contains(QStringLiteral("database primary")));
        bar->field()->clear();
        QTest::keyClicks(bar->field(), QStringLiteral("example"));
        QCOMPARE(bar->completer()->completionCount(), 1);
        QCOMPARE(bar->completer()->currentCompletion(), QStringLiteral("alice@recent.example.org:2222"));
        // Choosing an entry connects.
        bar->field()->clear();
        QTest::keyClicks(bar->field(), QStringLiteral("database"));
        emit bar->completer()->activated(bar->completer()->currentIndex());
        QCOMPARE(ws().pane(ws().activePane())->savedSessionId, id.toStdString());
        QTRY_VERIFY(bar->field()->text().isEmpty());
        // Recent hosts are offered only while the list is allowed.
        useOptions([](st::app::UiOptions& o) { o.rememberRecent = false; });
        bar->focusField();
        QTest::keyClicks(bar->field(), QStringLiteral("example"));
        QCOMPARE(bar->completer()->completionCount(), 0);
    }

    // P3: completion over 2,000 sessions.
    void completionIsFastWithManySessions() {
        for (int i = 0; i < 2000; ++i) QVERIFY(!create(ssh("server " + std::to_string(i))).isEmpty());
        ConnectBar* bar = m_window->connectBar();
        m_window->activateWindow();
        QElapsedTimer opened;
        opened.start();
        bar->focusField();
        const double focus = static_cast<double>(opened.nsecsElapsed()) / 1e6;
        QTRY_VERIFY(bar->field()->hasFocus());
        double worst = 0;
        QStringList each;
        for (const QChar ch : QStringLiteral("server 1999")) {
            QElapsedTimer t;
            t.start();
            QTest::keyClick(bar->field(), ch.toLatin1());
            const double ms = static_cast<double>(t.nsecsElapsed()) / 1e6;
            each << QString::number(ms, 'f', 1);
            worst = std::max(worst, ms);
        }
        QCOMPARE(bar->completer()->completionCount(), 1);
        // A session changes while the field is in use: the next letter also reads the list again.
        QVERIFY(!create(ssh("server x")).isEmpty());
        QElapsedTimer changed;
        changed.start();
        QTest::keyClick(bar->field(), Qt::Key_Backspace);
        const double afterChange = static_cast<double>(changed.nsecsElapsed()) / 1e6;
        qInfo("first letter after a change: %.1f ms, going to the field: %.1f ms", afterChange, focus);
        qInfo("slowest letter with 2,000 sessions: %.1f ms; each: %s", worst, qPrintable(each.join(QLatin1Char(' '))));
#ifdef NDEBUG
        QVERIFY2(worst <= 50.0, qPrintable(QString::number(worst)));
        QVERIFY2(afterChange <= 50.0, qPrintable(QString::number(afterChange)));
        QVERIFY2(focus <= 50.0, qPrintable(QString::number(focus)));
#endif
    }

    // ------------------------------------------------------------------------------ recent connections

    void recentConnections() {
        conntest::ParallelPeer peer([](int, conntest::net::SocketHandle s, conntest::ParallelPeer& p) { p.echo(s); });
        // Only what really connected is remembered.
        st::conn::RawTcpConfig raw;
        raw.endpoint.host = "127.0.0.1";
        raw.endpoint.port = peer.port();
        (void)c().openRawTcp(raw);
        QTRY_COMPARE_WITH_TIMEOUT(m_manager->recentTargets().value().size(), size_t(1), 10000);
        raw.endpoint.port = conntest::closedPort();
        const PaneId failing = *c().openRawTcp(raw);
        QTRY_COMPARE_WITH_TIMEOUT(c().terminal(failing)->status(), PaneStatus::Failed, 20000);
        QCOMPARE(m_manager->recentTargets().value().size(), size_t(1));
        const QString id = create(ssh("saved one"));
        m_window->openSavedSession(id);
        m_window->fillRecentMenu();
        QStringList entries = texts(m_window->recentMenu());
        QCOMPARE(entries.size(), 3);  // two entries and the command to clear
        QVERIFY(entries[0].contains(QStringLiteral("saved one")));  // newest first
        QVERIFY(entries[1].contains(QStringLiteral("Raw TCP 127.0.0.1:%1").arg(peer.port())));
        // Choosing one opens it.
        const int tabs = m_window->tabCount();
        m_window->recentMenu()->actions()[1]->trigger();
        QCOMPARE(m_window->tabCount(), tabs + 1);
        // Cleared: gone from the database, and earlier uses of saved sessions are not listed either.
        QTest::qWait(5);
        m_window->fillRecentMenu();
        m_window->recentMenu()->actions().last()->trigger();
        QVERIFY(m_manager->recentTargets().value().empty());
        m_window->fillRecentMenu();
        QVERIFY(texts(m_window->recentMenu())[0].contains(QStringLiteral("none yet")));
        // Switched off: nothing is recorded, and the menu says so.
        QVERIFY(m_manager->recordRecentTarget({Protocol::Ssh, "old.example.org", 22, "bob", 0}).ok());
        useOptions([](st::app::UiOptions& o) { o.rememberRecent = false; });
        QVERIFY(m_manager->recentTargets().value().empty());
        raw.endpoint.port = peer.port();
        const PaneId unseen = *c().openRawTcp(raw);
        QTRY_COMPARE_WITH_TIMEOUT(c().terminal(unseen)->status(), PaneStatus::Running, 10000);
        QVERIFY(m_manager->recentTargets().value().empty());
        m_window->fillRecentMenu();
        QVERIFY(texts(m_window->recentMenu())[0].contains(QStringLiteral("switched off")));
    }

    void recentTargetsAreLimitedAndHoldNothingElse() {
        for (int i = 0; i < st::sessions::kMaxRecentTargets + 20; ++i) {
            QVERIFY(m_manager->recordRecentTarget({Protocol::Ssh, "h" + std::to_string(i), 22, "u", 0}).ok());
        }
        QCOMPARE(m_manager->recentTargets().value().size(), static_cast<size_t>(st::sessions::kMaxRecentTargets));
        QVERIFY(!m_manager->recordRecentTarget({Protocol::Serial, "COM3", 1, "", 0}).ok());
        QVERIFY(!m_manager->recordRecentTarget({Protocol::Ssh, "", 22, "u", 0}).ok());
        QVERIFY(!m_manager->recordRecentTarget({Protocol::Ssh, "h", 0, "u", 0}).ok());
    }

    // ------------------------------------------------------------------------------- notification area

    void closingHidesInTheNotificationAreaOnlyWhenAskedFor() {
        TrayController::setAvailableForTesting(true);
        QVERIFY(!m_settings->uiOptions().closeToTray && !m_settings->uiOptions().minimizeToTray);  // off by default
        QVERIFY(!m_window->app().tray().active());
        const PaneId pane = *c().openLoopback();
        useOptions([](st::app::UiOptions& o) { o.closeToTray = true; });
        QVERIFY(m_window->app().tray().active());
        m_window->close();
        QVERIFY(!m_window->isVisible());
        QVERIFY(!m_window->app().quitting());
        QCOMPARE(c().terminal(pane)->status(), PaneStatus::Running);  // connections go on
        // What arrives meanwhile is new output.
        c().terminal(pane)->transport()->write("while hidden");
        QTRY_VERIFY(c().terminal(pane)->session()->receivedBytes() > 0);
        c().updateMarks(0);
        QVERIFY(c().marks(pane).newOutput);
        // The icon's menu brings it back.
        m_window->app().tray().fillMenu();
        QMenu* menu = m_window->app().tray().menu();
        QCOMPARE(menu->actions().first()->text(), m_window->windowTitle());
        menu->actions().first()->trigger();
        QVERIFY(m_window->isVisible());
        QVERIFY(!c().marks(pane).newOutput);
        // One of several windows closes as always.
        MainWindow* second = m_window->app().newWindow();
        second->close();
        QCOMPARE(m_window->app().windows().size(), size_t(1));
        // Exit ends the application although closing would hide it.
        QVERIFY(m_window->app().quit());
        QVERIFY(m_window->app().quitting());
        QCOMPARE(c().terminalCount(), 0);
    }

    void minimisedWindowsGoThereAndSwitchingOffBringsThemBack() {
        TrayController::setAvailableForTesting(true);
        (void)c().openLoopback();
        useOptions([](st::app::UiOptions& o) { o.minimizeToTray = true; });
        m_window->showMinimized();
        QTRY_VERIFY(!m_window->isVisible());
        m_window->app().tray().showAll();
        QTRY_VERIFY(m_window->isVisible() && !m_window->isMinimized());
        // Closing is not affected by this option.
        QVERIFY(!m_window->app().tray().takesClosed());
        m_window->showMinimized();
        QTRY_VERIFY(!m_window->isVisible());
        useOptions([](st::app::UiOptions& o) { o.minimizeToTray = false; });
        QVERIFY(m_window->isVisible());  // never hidden without a way back
        QVERIFY(!m_window->app().tray().active());
    }

    void withoutANotificationAreaNoWindowIsHidden() {
        TrayController::setAvailableForTesting(false);
        (void)c().openLoopback();
        useOptions([](st::app::UiOptions& o) { o.closeToTray = o.minimizeToTray = true; });
        QVERIFY(!m_window->app().tray().active());
        m_window->showMinimized();
        QTest::qWait(50);
        QVERIFY(m_window->isVisible());
        m_window->close();
        QVERIFY(m_window->app().quitting());  // closing the last window ends the application as usual
    }

    void theIconsMenuOpensSessionsAndSnapshots() {
        TrayController::setAvailableForTesting(true);
        auto s = ssh("in folder");
        s.folderId = m_manager->createFolder("Lab", std::nullopt).value().id;
        const QString id = create(s);
        create(ssh("at top"));
        m_window->openSavedSession(id);
        QVERIFY(m_manager->saveSnapshot("evening", toJson(c().snapshotWorkspace())).ok());
        c().closeAllTabs();
        useOptions([](st::app::UiOptions& o) { o.closeToTray = true; });
        m_window->close();
        QVERIFY(!m_window->isVisible());
        auto& tray = m_window->app().tray();
        tray.fillMenu();
        const auto submenu = [&](const QString& title) -> QMenu* {
            for (QAction* a : tray.menu()->actions()) {
                if (a->menu() != nullptr && a->text().remove(QLatin1Char('&')) == title) return a->menu();
            }
            return nullptr;
        };
        QMenu* sessions = submenu(QStringLiteral("Sessions"));
        QVERIFY(sessions != nullptr);
        QCOMPARE(texts(sessions), (QStringList{QStringLiteral("Lab"), QStringLiteral("at top")}));
        QMenu* lab = sessions->actions().first()->menu();
        QVERIFY(lab != nullptr);
        lab->actions().first()->trigger();
        QVERIFY(m_window->isVisible());
        QCOMPARE(m_window->tabCount(), 1);
        tray.fillMenu();
        submenu(QStringLiteral("Snapshots"))->actions().first()->trigger();
        QCOMPARE(m_window->app().windows().size(), size_t(2));
        QVERIFY(m_window->app().quit());
    }
};

QTEST_MAIN(StartupUiTest)
#include "test_startup_ui.moc"
