// Phase 15 part 4: the Active Sessions panel, editing several sessions, credential sets, the default session and the CSV
// import, driven through the widgets a user sees. Connections go to local test peers; the credential store is in memory.
#include <QAbstractItemView>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalSpy>
#include <QSpinBox>
#include <QTableView>
#include <QTableWidget>
#include <QTreeView>
#include <QtTest>
#include <algorithm>
#include <filesystem>

#include "app/Settings.h"
#include "conn_fixture.h"
#include "security/InMemoryCredentialStore.h"
#include "sessions/SessionManager.h"
#include "ui/ActiveSessionsPanel.h"
#include "ui/ActiveTerminal.h"
#include "ui/BulkEditDialog.h"
#include "ui/CredentialSetsDialog.h"
#include "ui/DelimitedImportDialog.h"
#include "ui/MainWindow.h"
#include "ui/ReconnectScheduler.h"
#include "ui/SessionBrowser.h"
#include "ui/SessionEditorDialog.h"
#include "ui/SessionImportDialog.h"
#include "ui/WindowManager.h"
#include "ui/WorkspaceController.h"
#include "ui/terminal/TerminalView.h"

using namespace st::ui;
using namespace st::workspace;
using namespace st::sessions;
using st::security::SecureString;

namespace {
QStringList texts(const QMenu* menu) {
    QStringList out;
    for (const QAction* a : menu->actions()) {
        if (!a->isSeparator()) out << a->text();
    }
    return out;
}
}  // namespace

class ManagerUiTest : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    std::unique_ptr<st::app::Settings> m_settings;
    std::shared_ptr<st::security::InMemoryCredentialStore> m_store;
    std::unique_ptr<SessionManager> m_manager;
    std::unique_ptr<MainWindow> m_window;
    int m_counter = 0;

    WorkspaceController& c() { return m_window->controller(); }
    const Workspace& ws() { return c().workspace(); }
    ActiveSessionsPanel& panel() { return *m_window->activeSessions(); }
    QString create(const SavedSession& s) {
        auto r = m_manager->createSession(s);
        return r.ok() ? QString::fromStdString(r.value().id) : QString();
    }
    static SavedSession ssh(const std::string& name) {
        SavedSession s;
        s.name = name;
        s.protocol = Protocol::Ssh;
        s.ssh.host = name + ".example";
        s.ssh.username = "alice";
        s.ssh.auth = SshAuthMethod::Password;
        return s;
    }
    static SavedSession raw(const std::string& name, int port, st::ssh::ReconnectMode mode = st::ssh::ReconnectMode::Off) {
        SavedSession s;
        s.name = name;
        s.protocol = Protocol::RawTcp;
        s.raw.host = "127.0.0.1";
        s.raw.port = port;
        s.raw.reconnectMode = mode;
        return s;
    }
    QString cell(int row, int column) { return panel().view()->model()->index(row, column).data().toString(); }
    int rows() { return panel().view()->model()->rowCount(); }
    void showPanel() {
        if (m_window->activeSessionsDock()->isHidden()) m_window->action(ActionId::ToggleActiveSessions)->trigger();
        QTRY_VERIFY(panel().isVisible());
    }
    // Runs `act` on the modal dialog of type T that `open` shows.
    template <typename T>
    static bool withDialog(const std::function<void()>& open, const std::function<void(T&)>& act) {
        bool seen = false;
        QTimer poll;
        poll.setInterval(20);
        connect(&poll, &QTimer::timeout, [&] {
            auto* d = qobject_cast<T*>(QApplication::activeModalWidget());
            if (seen || d == nullptr) return;
            seen = true;
            poll.stop();
            act(*d);
            if (d->isVisible()) static_cast<QDialog*>(d)->done(QDialog::Rejected);
        });
        poll.start();
        open();
        return seen;
    }

private slots:
    void init() {
        const QString n = QString::number(++m_counter);
        m_settings = std::make_unique<st::app::Settings>(m_dir.filePath(n + QStringLiteral(".ini")));
        m_store = std::make_shared<st::security::InMemoryCredentialStore>();
        auto opened = SessionManager::open(std::filesystem::path(m_dir.filePath(n + QStringLiteral(".db")).toStdWString()), m_store);
        QVERIFY2(opened.ok(), opened.ok() ? "" : opened.error().message.c_str());
        m_manager = std::move(opened).value();
        m_window = std::make_unique<MainWindow>(*m_settings);
        m_window->setDataDirectory(m_dir.path());
        m_window->setSessionManager(m_manager.get());
        m_window->resize(1100, 700);
        m_window->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
    }
    void cleanup() {
        m_window.reset();
        m_manager.reset();
        m_settings.reset();
    }

    // ---------------------------------------------------------------------------------------- Active Sessions

    void thePanelListsEveryPaneOfEveryWindow() {
        conntest::ParallelPeer peer([](int, conntest::net::SocketHandle s, conntest::ParallelPeer& p) { p.echo(s); });
        QVERIFY(m_window->activeSessionsDock()->isHidden());  // not there until it is asked for
        showPanel();
        QCOMPARE(rows(), 0);
        const auto* header = panel().view()->horizontalHeader();
        for (int column = 0; column < ActiveSessionsModel::kColumns; ++column) QVERIFY2(header->sectionSize(column) >= header->sectionSizeHint(column), qPrintable(QString::number(column)));
        m_window->openSavedSession(create(raw("alpha", peer.port())));
        const PaneId alpha = ws().activePane();
        m_window->openSavedSession(create(raw("beta", peer.port())), Placement::NewPane);
        MainWindow* second = m_window->app().newWindow();
        second->openSavedSession(create(raw("gamma", peer.port())));
        const PaneId gamma = ws().activePane();
        QTRY_COMPARE(rows(), 3);
        QTRY_COMPARE(cell(2, ActiveSessionsModel::State), QStringLiteral("Running"));
        QCOMPARE(cell(0, ActiveSessionsModel::Name), QStringLiteral("alpha"));
        QCOMPARE(cell(1, ActiveSessionsModel::Name), QStringLiteral("beta"));
        QCOMPARE(cell(2, ActiveSessionsModel::Name), QStringLiteral("gamma"));
        QCOMPARE(cell(0, ActiveSessionsModel::Target), QStringLiteral("127.0.0.1:%1").arg(peer.port()));
        QCOMPARE(cell(0, ActiveSessionsModel::WindowColumn), QStringLiteral("1"));
        QCOMPARE(cell(2, ActiveSessionsModel::WindowColumn), QStringLiteral("2"));
        QTRY_VERIFY_WITH_TIMEOUT(cell(0, ActiveSessionsModel::Duration) >= QStringLiteral("0:00:01"), 4000);

        // Show brings the pane to the front, in its own window.
        QSignalSpy shown(&panel(), &ActiveSessionsPanel::showPane);
        panel().selectPanes({alpha});
        m_window->showPaneAnywhere(gamma);
        QCOMPARE(ws().activePane(), gamma);
        QCOMPARE(m_window->app().activeWindow(), second);
        emit panel().view()->activated(panel().view()->model()->index(0, 0));
        QCOMPARE(shown.count(), 1);
        QCOMPARE(m_window->app().activeWindow(), m_window.get());
        QCOMPARE(ws().activePane(), alpha);

        // The filter matches any column; the selection of a hidden row goes.
        panel().filter()->setText(QStringLiteral("GAMMA"));
        QCOMPARE(rows(), 1);
        panel().filter()->setText(QStringLiteral("127.0.0.1"));
        QCOMPARE(rows(), 3);
        panel().filter()->clear();

        // A pane that closes takes its row along and leaves the selection of the others alone.
        panel().selectPanes({gamma});
        c().closePane(alpha);
        QTRY_COMPARE(rows(), 2);
        QCOMPARE(panel().selected(), std::vector<PaneId>{gamma});
    }

    void disconnectingSeveralKeepsTheirPanes() {
        conntest::ParallelPeer peer([](int, conntest::net::SocketHandle s, conntest::ParallelPeer& p) {
            conntest::MultiPeer::sendAll(s, "hello\r\n");
            p.echo(s);
        });
        c().setReconnectTiming([] {
            st::ssh::ReconnectSettings t;
            t.initialDelay = std::chrono::milliseconds(50);
            return t;
        }());
        showPanel();
        std::vector<PaneId> panes;
        for (const char* name : {"a", "b", "c"}) {
            m_window->openSavedSession(create(raw(name, peer.port(), st::ssh::ReconnectMode::Automatic)));
            panes.push_back(ws().activePane());
        }
        for (const PaneId p : panes) QTRY_COMPARE(ws().pane(p)->status, PaneStatus::Running);
        QTRY_VERIFY(c().terminal(panes[0])->view()->visibleText().contains(QStringLiteral("hello")));
        QTRY_COMPARE(rows(), 3);
        panel().selectPanes({panes[0], panes[2]});
        QCOMPARE(panel().selected().size(), size_t(2));
        QMenu menu;
        panel().fillMenu(&menu);
        QCOMPARE(texts(&menu), (QStringList{QStringLiteral("&Show"), QStringLiteral("&Disconnect"), QStringLiteral("&Reconnect"), QStringLiteral("&Close"), QStringLiteral("&Lock...")}));
        QVERIFY(!menu.actions().front()->isEnabled());  // several rows cannot be shown at once
        panel().disconnectSelected();
        QTRY_VERIFY(!c().canDisconnect(panes[0]) && !c().canDisconnect(panes[2]));
        QTest::qWait(600);  // well beyond the automatic reconnect's delay
        QCOMPARE(ws().pane(panes[0])->status, PaneStatus::Disconnected);
        QCOMPARE(ws().pane(panes[2])->status, PaneStatus::Disconnected);
        QCOMPARE(ws().pane(panes[1])->status, PaneStatus::Running);
        QCOMPARE(ws().paneCount(), size_t(3));
        QVERIFY(c().terminal(panes[0])->view()->visibleText().contains(QStringLiteral("hello")));  // the screen stays
        const qint64 lasted = c().connectedSeconds(panes[0]);
        QTest::qWait(1100);
        QCOMPARE(c().connectedSeconds(panes[0]), lasted);  // the duration stops with the connection
        panel().reconnectSelected();
        QTRY_COMPARE(ws().pane(panes[0])->status, PaneStatus::Running);
        QTRY_COMPARE(ws().pane(panes[2])->status, PaneStatus::Running);
        panel().selectPanes(panes);
        panel().closeSelected();
        QTRY_COMPARE(rows(), 0);
        QCOMPARE(ws().paneCount(), size_t(0));
    }

    void aWaitingReconnectIsDisconnectedToo() {
        conntest::ParallelPeer peer([](int, conntest::net::SocketHandle, conntest::ParallelPeer&) {});  // closes at once
        c().setReconnectTiming([] {
            st::ssh::ReconnectSettings t;
            t.initialDelay = std::chrono::milliseconds(60000);
            t.maxDelay = std::chrono::milliseconds(60000);
            return t;
        }());
        m_window->openSavedSession(create(raw("flaky", peer.port(), st::ssh::ReconnectMode::Automatic)));
        const PaneId p = ws().activePane();
        QTRY_VERIFY(c().reconnectScheduler(p) != nullptr && c().reconnectScheduler(p)->phase() == ReconnectScheduler::Phase::Waiting);
        QVERIFY(c().canDisconnect(p));
        c().disconnectPane(p);
        QCOMPARE(c().reconnectScheduler(p)->phase(), ReconnectScheduler::Phase::Stopped);
        QVERIFY(!c().canDisconnect(p));
    }

    // M1: one refresh with 100 panes takes 5 ms (Release).
    void aHundredPanesAreCheapToList() {
        std::vector<QString> ids;
        for (int i = 0; i < 20; ++i) ids.push_back(create(ssh("host-" + std::to_string(i))));
        c().setLaunchPolicy({1, 100000, 0});  // nothing connects during the measurement
        for (int i = 0; i < 100; ++i) c().openLoopback(i % 4 == 0 ? Placement::NewTab : Placement::NewPane);
        showPanel();
        panel().refresh();
        QCOMPARE(rows(), 100);
        QElapsedTimer t;
        std::vector<double> ms;
        for (int i = 0; i < 50; ++i) {
            t.start();
            panel().refresh();
            ms.push_back(static_cast<double>(t.nsecsElapsed()) / 1e6);
        }
        std::ranges::sort(ms);
        qInfo("a refresh with 100 panes: median %.2f ms, longest %.2f ms", ms[25], ms.back());
#ifdef NDEBUG
        QVERIFY2(ms[25] <= 5.0, qPrintable(QString::number(ms[25])));
#endif
    }

    void durationsRead() {
        QCOMPARE(durationText(-1), QString());
        QCOMPARE(durationText(0), QStringLiteral("0:00:00"));
        QCOMPARE(durationText(3723), QStringLiteral("1:02:03"));
        QCOMPARE(durationText(2 * 86400 + 3 * 3600 + 4 * 60), QStringLiteral("2 d 3:04"));
    }

    // ----------------------------------------------------------------------------------------- several at once

    void severalSessionsAreChangedAfterAPreviewAndPutBack() {
        const auto folder = m_manager->createFolder("prod", std::nullopt).value().id;
        auto a = ssh("a"), b = ssh("b"), outside = ssh("outside");
        a.folderId = b.folderId = folder;
        a.favorite = true;
        const auto idA = create(a).toStdString(), idB = create(b).toStdString(), idOutside = create(outside).toStdString();
        SessionBrowser* browser = m_window->sessionBrowser();
        browser->reload();
        browser->view()->setCurrentIndex(browser->model()->indexOf(folder));
        QCOMPARE(browser->selectedSessions().size(), size_t(2));
        QMenu menu;
        browser->fillContextMenu(&menu, browser->view()->currentIndex());
        QVERIFY(texts(&menu).contains(QStringLiteral("Edit Several Sessions...")));

        QVERIFY(withDialog<BulkEditDialog>([&] { browser->editSeveralSelected(); }, [&](BulkEditDialog& d) {
            QVERIFY(!d.applyButton()->isEnabled());                       // nothing is checked
            QVERIFY(!d.editor(BulkField::Port)->isEnabled());
            QVERIFY(!d.check(BulkField::BaudRate)->isEnabled());          // neither is a serial session
            d.check(BulkField::Port)->setChecked(true);
            qobject_cast<QSpinBox*>(d.editor(BulkField::Port))->setValue(2200);
            QCOMPARE(d.preview()->rowCount(), 2);
            QCOMPARE(d.preview()->item(0, 2)->text(), QStringLiteral("22"));
            QCOMPARE(d.preview()->item(0, 3)->text(), QStringLiteral("2200"));
            // A value the validation refuses cannot be applied, and the dialog says why.
            d.check(BulkField::Username)->setChecked(true);
            QVERIFY(!d.applyButton()->isEnabled());
            QVERIFY(!d.problem()->text().isEmpty());
            qobject_cast<QLineEdit*>(d.editor(BulkField::Username))->setText(QStringLiteral("ops"));
            QVERIFY(d.applyButton()->isEnabled());
            QCOMPARE(m_manager->getSession(idA).value().ssh.port, 22);    // nothing is stored yet
            d.accept();
            QCOMPARE(d.changedSessions(), 2);
        }));
        QCOMPARE(m_manager->getSession(idA).value().ssh.port, 2200);
        QCOMPARE(m_manager->getSession(idB).value().ssh.username, std::string("ops"));
        QCOMPARE(m_manager->getSession(idOutside).value().ssh.port, 22);
        browser->undoEditSeveral();
        QCOMPARE(m_manager->getSession(idA).value().ssh.port, 22);
        QCOMPARE(m_manager->getSession(idB).value().ssh.username, std::string("alice"));
    }

    void severalRowsShareAMenuAndAQuestion() {
        for (const char* name : {"a", "b", "c"}) create(ssh(name));
        (void)m_manager->createFolder("empty", std::nullopt);
        SessionBrowser* browser = m_window->sessionBrowser();
        browser->reload();
        auto* view = browser->view();
        const auto select = [&](const QStringList& names) {
            view->clearSelection();
            for (int r = 0; r < browser->model()->rowCount(); ++r) {
                const QModelIndex i = browser->model()->index(r, 0);
                if (names.contains(i.data().toString())) view->selectionModel()->select(i, QItemSelectionModel::Select | QItemSelectionModel::Rows);
            }
        };
        select({QStringLiteral("a"), QStringLiteral("c")});
        QMenu menu;
        browser->fillContextMenu(&menu, view->selectionModel()->selectedRows().front());
        QCOMPARE(texts(&menu), (QStringList{QStringLiteral("Edit Several Sessions..."), QStringLiteral("Move to..."), QStringLiteral("Delete\tDel")}));
        // With a folder among them nothing is deleted and no question appears.
        select({QStringLiteral("a"), QStringLiteral("empty")});
        browser->deleteSelected();
        QCOMPARE(m_manager->listSessions().value().size(), size_t(3));
        select({QStringLiteral("a"), QStringLiteral("c")});
        QVERIFY(withDialog<QMessageBox>([&] { browser->deleteSelected(); }, [](QMessageBox& box) {
            QCOMPARE(box.defaultButton()->text(), QStringLiteral("Keep"));
            for (auto* b : box.buttons()) {
                if (b->text() == QStringLiteral("Delete")) b->click();
            }
        }));
        QCOMPARE(m_manager->listSessions().value().size(), size_t(1));
        QCOMPARE(m_manager->listSessions().value().front().name, std::string("b"));
    }

    // 1.0 offered "★ name" as the new name of a favourite and stored the star.
    void renamingAFavouriteOffersItsName() {
        auto s = ssh("web");
        s.favorite = true;
        const auto id = create(s).toStdString();
        SessionBrowser* browser = m_window->sessionBrowser();
        browser->reload();
        browser->view()->setCurrentIndex(browser->model()->indexOf(id));
        QVERIFY(withDialog<QInputDialog>([&] { browser->renameSelected(); }, [](QInputDialog& d) {
            QCOMPARE(d.textValue(), QStringLiteral("web"));
            d.accept();
        }));
        QCOMPARE(m_manager->getSession(id).value().name, std::string("web"));
    }

    // ---------------------------------------------------------------------------------------- credential sets

    void aSetIsCreatedUsedAndDeletedWithAQuestion() {
        CredentialSetsDialog dialog(*m_manager);
        {
            CredentialSetEditor editor(*m_manager, {});
            QCOMPARE(editor.secretEdit()->echoMode(), QLineEdit::Password);
            editor.accept();
            QVERIFY(!editor.problem()->isHidden());  // a name is needed
            editor.nameEdit()->setText(QStringLiteral("ops"));
            editor.userEdit()->setText(QStringLiteral("deploy"));
            editor.secretEdit()->setText(QStringLiteral("hunter2"));
            editor.accept();
            QCOMPARE(editor.result(), static_cast<int>(QDialog::Accepted));
            QVERIFY(editor.secretEdit()->text().isEmpty());
        }
        QCOMPARE(dialog.list()->count(), 1);
        QVERIFY(dialog.details()->text().contains(QStringLiteral("deploy")));
        QVERIFY(dialog.details()->text().contains(QStringLiteral("saved in the Windows credential store")));
        const auto set = m_manager->listCredentialSets().value().front();

        // The session editor: the set replaces the password field and lends its user name.
        auto s = ssh("web");
        s.ssh.username.clear();
        SessionEditorDialog editor(*m_manager, s, true, {});
        editor.credentialSetCombo()->setCurrentIndex(editor.credentialSetCombo()->findText(QStringLiteral("ops")));
        QVERIFY(!editor.secretEdit()->isEnabled());
        QVERIFY(editor.userEdit()->placeholderText().contains(QStringLiteral("deploy")));
        editor.setWarningConfirmation([](const QString&) { return true; });
        editor.accept();
        QCOMPARE(editor.result(), static_cast<int>(QDialog::Accepted));
        QCOMPARE(m_manager->getSession(editor.savedId()).value().credentialSetId, std::optional(set.id));
        QVERIFY2(dialog.details()->text().contains(QStringLiteral("Used by 1")), qPrintable(dialog.details()->text()));

        QString asked;
        dialog.confirm = [&](const QString& q) {
            asked = q;
            return false;
        };
        dialog.deleteSelected();
        QVERIFY2(asked.contains(QStringLiteral("web")), qPrintable(asked));  // says where it is used
        QCOMPARE(m_manager->listCredentialSets().value().size(), size_t(1));
        dialog.confirm = [](const QString&) { return true; };
        dialog.deleteSelected();
        QCOMPARE(dialog.list()->count(), 0);
        QCOMPARE(m_store->size(), size_t(0));
        QCOMPARE(m_manager->getSession(editor.savedId()).value().ssh.username, std::string("deploy"));
    }

    void alwaysAskTakesNoSecret() {
        CredentialSetEditor editor(*m_manager, {});
        editor.nameEdit()->setText(QStringLiteral("vault"));
        editor.secretEdit()->setText(QStringLiteral("hunter2"));
        editor.alwaysAskCheck()->setChecked(true);
        QVERIFY(editor.secretEdit()->text().isEmpty());
        QVERIFY(!editor.secretEdit()->isEnabled());
        editor.accept();
        QCOMPARE(editor.result(), static_cast<int>(QDialog::Accepted));
        QCOMPARE(m_store->size(), size_t(0));
    }

    // ---------------------------------------------------------------------------------------- default session

    void newSessionsStartWithTheDefaultValues() {
        SessionBrowser* browser = m_window->sessionBrowser();
        const auto existing = create(ssh("before")).toStdString();
        QVERIFY(withDialog<SessionEditorDialog>([&] { browser->editDefaultSession(); }, [](SessionEditorDialog& d) {
            QCOMPARE(d.windowTitle(), QStringLiteral("Default Session"));
            for (const QWidget* w : std::initializer_list<const QWidget*>{d.nameEdit(), d.folderCombo(), d.hostEdit(), d.secretEdit()}) QVERIFY(!w->isVisibleTo(&d));
            d.portSpin()->setValue(2200);
            d.userEdit()->setText(QStringLiteral("deploy"));
            d.accept();
        }));
        QCOMPARE(m_manager->defaultSession().value().ssh.port, 2200);
        QCOMPARE(m_manager->getSession(existing).value().ssh.port, 22);  // no existing session changes
        QVERIFY(withDialog<SessionEditorDialog>([&] { browser->newSession(Protocol::Ssh); }, [](SessionEditorDialog& d) {
            QCOMPARE(d.portSpin()->value(), 2200);
            QCOMPARE(d.userEdit()->text(), QStringLiteral("deploy"));
            QVERIFY(d.hostEdit()->text().isEmpty());
            QVERIFY(!d.isDirty());
        }));
    }

    // ------------------------------------------------------------------------------------------------- import

    void aCsvFileIsMappedPreviewedAndImported() {
        const QString path = m_dir.filePath(QStringLiteral("hosts-%1.csv").arg(m_counter));
        {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("Box;Group;Address;Login;Password\nweb;Prod;web1;deploy;hunter2\ndb;Prod;db1:2200;;hunter3\nbad;Prod;u:hunter4@x;;\n");
        }
        create(ssh("unrelated"));
        bool preview = false;
        QTimer second;  // the preview opens from inside the first dialog's command, after it closed
        second.setInterval(30);
        connect(&second, &QTimer::timeout, this, [&] {
            auto* d = qobject_cast<SessionImportDialog*>(QApplication::activeModalWidget());
            if (d == nullptr || preview) return;
            preview = true;
            QCOMPARE(d->plan().count(ImportPlan::Status::New), 3);  // the folder and two sessions
            for (auto* b : d->findChildren<QPushButton*>()) {
                if (b->text() == QStringLiteral("Import")) b->click();
            }
        });
        second.start();
        QVERIFY(withDialog<DelimitedImportDialog>([&] { m_window->importDelimitedText(path); }, [](DelimitedImportDialog& d) {
            QCOMPARE(d.delimiterBox()->currentData().toChar(), QLatin1Char(';'));
            QVERIFY(d.headerCheck()->isChecked());
            QCOMPARE(d.columns()->rowCount(), 5);
            QVERIFY(d.useBox(4) == nullptr);  // the password column cannot be chosen ...
            for (int r = 0; r < d.columns()->rowCount(); ++r) {
                for (int col = 0; col < 2; ++col) QVERIFY(!d.columns()->item(r, col)->text().contains(QStringLiteral("hunter")));  // ... nor seen
            }
            QCOMPARE(d.useBox(0)->currentData().toInt(), static_cast<int>(st::textimport::Field::Ignore));  // "Box" says nothing
            d.useBox(0)->setCurrentIndex(d.useBox(0)->findData(static_cast<int>(st::textimport::Field::Name)));
            d.useBox(1)->setCurrentIndex(d.useBox(1)->findData(static_cast<int>(st::textimport::Field::Name)));
            QVERIFY(!d.nextButton()->isEnabled());  // two columns for the name
            d.useBox(1)->setCurrentIndex(d.useBox(1)->findData(static_cast<int>(st::textimport::Field::Folder)));
            d.userEdit()->setText(QStringLiteral("ops"));
            QVERIFY(d.nextButton()->isEnabled());
            d.accept();
        }));
        QVERIFY(preview);
        const auto all = m_manager->listSessions().value();
        QCOMPARE(all.size(), size_t(3));
        const auto db = std::ranges::find_if(all, [](const auto& s) { return s.name == "db"; });
        QVERIFY(db != all.end());
        QCOMPARE(db->ssh.port, 2200);
        QCOMPARE(db->ssh.username, std::string("ops"));
        QVERIFY(db->folderId.has_value());
        QCOMPARE(m_store->size(), size_t(0));
        QCOMPARE(m_window->sessionBrowser()->model()->rowCount(), 2);
    }

    // Invented data in the structure of a SecureCRT export: read on another thread, one question for the missing user name,
    // then the usual preview. The stored password in the file reaches nothing.
    void aSecureCrtExportIsImported() {
        const QString path = m_dir.filePath(QStringLiteral("crt-%1.xml").arg(m_counter));
        {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("<?xml version=\"1.0\" encoding=\"UTF-8\"?><VanDyke version=\"3.0\"><key name=\"Sessions\"><key name=\"Lab\"><key name=\"web\">"
                    "<dword name=\"Is Session\">1</dword><string name=\"Protocol Name\">SSH2</string><string name=\"Hostname\">web1</string>"
                    "<string name=\"Password V2\">03:hunter2</string><dword name=\"[SSH2] Port\">2222</dword></key></key></key></VanDyke>");
        }
        QStringList seen;
        QTimer answer;
        answer.setInterval(30);
        connect(&answer, &QTimer::timeout, this, [&] {
            QWidget* modal = QApplication::activeModalWidget();
            if (auto* ask = qobject_cast<QInputDialog*>(modal)) {
                seen << QStringLiteral("user");
                ask->setTextValue(QStringLiteral("ops"));
                ask->accept();
            } else if (auto* d = qobject_cast<SessionImportDialog*>(modal); d != nullptr && !seen.contains(QStringLiteral("preview"))) {
                seen << QStringLiteral("preview");
                QCOMPARE(d->plan().count(ImportPlan::Status::New), 2);
                for (auto* b : d->findChildren<QPushButton*>()) {
                    if (b->text() == QStringLiteral("Import")) b->click();
                }
            }
        });
        answer.start();
        m_window->importSecureCrt(path);
        QCOMPARE(seen, (QStringList{QStringLiteral("user"), QStringLiteral("preview")}));
        const auto all = m_manager->listSessions().value();
        QCOMPARE(all.size(), size_t(1));
        QCOMPARE(all.front().ssh.username, std::string("ops"));
        QCOMPARE(all.front().ssh.port, 2222);
        QVERIFY(all.front().folderId.has_value());
        QCOMPARE(m_store->size(), size_t(0));
    }

    void filesInOtherEncodings() {
        QString note;
        QCOMPARE(textFileToUtf8(QByteArray("\xef\xbb\xbfN\xc3\xa4me"), &note), std::string("N\xc3\xa4me"));
        QVERIFY(note.isEmpty());
        const QString wide = QStringLiteral("Näme");
        QByteArray utf16("\xff\xfe");
        utf16.append(reinterpret_cast<const char*>(wide.utf16()), wide.size() * 2);
        QCOMPARE(textFileToUtf8(utf16, &note), std::string("N\xc3\xa4me"));
        QVERIFY(note.isEmpty());
        QVERIFY(!textFileToUtf8(QByteArray("N\xe4me"), &note).empty());
        QVERIFY(!note.isEmpty());
    }
};

QTEST_MAIN(ManagerUiTest)
#include "test_manager_ui.moc"
