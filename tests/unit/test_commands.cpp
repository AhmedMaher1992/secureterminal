// Phase 16 part 4: commands (docs/productivity/commands.md). The store and its migration, the Command Manager, button bars per
// window, targets with their question, the command window with its history and its immediate mode, export and import. What is
// sent is checked at the peers.
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDirIterator>
#include <QDockWidget>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QTreeWidget>
#include <QtTest>
#include <atomic>
#include <filesystem>
#include <mutex>

#include "app/Settings.h"
#include "conn_fixture.h"
#include "platform/windows/PrivateFile.h"
#include "security/InMemoryCredentialStore.h"
#include "sessions/Portability.h"
#include "sessions/Schema.h"
#include "sessions/SessionManager.h"
#include "storage/Database.h"
#include "terminal/TerminalSession.h"
#include "ui/ActiveSessionsPanel.h"
#include "ui/ActiveTerminal.h"
#include "ui/ButtonBar.h"
#include "ui/CommandHistory.h"
#include "ui/CommandPanel.h"
#include "ui/CommandWindow.h"
#include "ui/LockService.h"
#include "ui/MacroDialogs.h"
#include "ui/MainWindow.h"
#include "ui/SessionImportDialog.h"
#include "ui/WindowManager.h"
#include "ui/WorkspaceController.h"
#include "workspace/WorkspaceState.h"

using namespace st::ui;
using namespace st::workspace;
using namespace st::sessions;
using st::security::SecureString;

namespace {

// A peer that says "$ ", keeps every byte it gets, and says what a test tells it to.
class Recorder {
public:
    Recorder()
        : m_peer([this](int, conntest::net::SocketHandle s, conntest::ParallelPeer&) {
              conntest::MultiPeer::sendAll(s, "$ ");
              char buffer[4096];
              while (!m_stop) {
                  {
                      std::lock_guard l(m_mutex);
                      if (!m_say.isEmpty()) {
                          conntest::MultiPeer::sendAll(s, m_say);
                          m_say.clear();
                      }
                  }
                  auto io = st::ssh::net::IoStatus::Ok;
                  const long n = st::ssh::net::recvSome(s, buffer, sizeof buffer, io);
                  if (io == st::ssh::net::IoStatus::Closed || io == st::ssh::net::IoStatus::Error) return;
                  if (n <= 0) {
                      QThread::msleep(1);
                      continue;
                  }
                  std::lock_guard l(m_mutex);
                  m_received.append(buffer, n);
              }
          }) {}
    ~Recorder() { m_stop = true; }
    [[nodiscard]] int port() const { return m_peer.port(); }
    void say(const QByteArray& text) {
        std::lock_guard l(m_mutex);
        m_say += text;
    }
    QByteArray take() {
        std::lock_guard l(m_mutex);
        return std::exchange(m_received, {});
    }
    QByteArray received() {
        std::lock_guard l(m_mutex);
        return m_received;
    }

private:
    std::atomic<bool> m_stop{false};
    std::mutex m_mutex;
    QByteArray m_received, m_say;
    conntest::ParallelPeer m_peer;
};

QStringList labels(const ButtonBar* bar) {
    QStringList out;
    for (const QAction* a : bar->buttonActions()) out << a->text();
    return out;
}

}  // namespace

class CommandsTest : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    std::unique_ptr<st::app::Settings> m_settings;
    std::unique_ptr<SessionManager> m_manager;
    std::unique_ptr<MainWindow> m_window;
    QString m_data;
    int m_counter = 0;

    SessionManager& m() { return *m_manager; }
    WorkspaceController& c() { return m_window->controller(); }
    const Workspace& ws() { return c().workspace(); }
    MacroButton command(const std::string& label, const std::string& text, const Id& folder = {}, CommandTarget target = CommandTarget::Active) {
        MacroButton b;
        b.label = label;
        b.sendText = text;
        b.appendEnter = true;
        b.folderId = folder;
        b.target = target;
        auto made = m().createButton(b);
        return made.ok() ? made.value() : MacroButton{};
    }
    PaneId open(int port, const char* name, MainWindow* in = nullptr) {
        SavedSession s;
        s.name = std::string(name) + " " + std::to_string(++m_counter);
        s.protocol = Protocol::RawTcp;
        s.raw.host = "127.0.0.1";
        s.raw.port = port;
        (in != nullptr ? in : m_window.get())->openSavedSession(QString::fromStdString(m().createSession(s).value().id));
        const PaneId p = ws().activePane();
        const bool up = QTest::qWaitFor([&] { return c().terminal(p)->status() == PaneStatus::Running && c().terminal(p)->view()->visibleText().contains(QLatin1Char('$')); }, 10000);
        return up ? p : kNoId;
    }
    void openWindow() {
        m_window = std::make_unique<MainWindow>(*m_settings);
        m_window->setDataDirectory(m_data);
        m_window->setSessionManager(m_manager.get());
        m_window->resize(1200, 800);
        m_window->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
        c().locks().setHashForTesting([](std::string_view password, const std::vector<std::uint8_t>&) { return std::vector<std::uint8_t>(password.begin(), password.end()); });
    }
    void show(ActionId dock) {
        if (!m_window->action(dock)->isChecked()) m_window->action(dock)->trigger();
    }

private slots:
    void init() {
        const QString n = QString::number(++m_counter);
        m_data = m_dir.filePath(QStringLiteral("data") + n);
        QVERIFY(QDir().mkpath(m_data));
        m_settings = std::make_unique<st::app::Settings>(m_dir.filePath(n + QStringLiteral(".ini")));
        auto opened = SessionManager::open(std::filesystem::path(m_dir.filePath(n + QStringLiteral(".db")).toStdWString()),
                                           std::make_shared<st::security::InMemoryCredentialStore>());
        QVERIFY(opened.ok());
        m_manager = std::move(opened).value();
        openWindow();
    }
    void cleanup() {
        m_window.reset();
        m_manager.reset();
        m_settings.reset();
    }

    // ------------------------------------------------------------------------------------------------- the store

    // C3: a database of 1.1.0 with buttons and macros. Every button is there, in its place, in one folder.
    void buttonsOf11BecomeCommands() {
        const auto path = std::filesystem::path(m_dir.filePath(QStringLiteral("v15.db")).toStdWString());
        const auto all = sessionMigrations();
        const std::vector<st::storage::Migration> old(all.begin(), all.begin() + 15);
        QStringList before;
        {
            auto db = st::storage::Database::open(path);
            (void)st::storage::migrate(*db, old);
            const std::string session = newId();
            db->exec("INSERT INTO sessions(id, name, protocol, created_at, modified_at) VALUES ('" + session + "', 'shell', 'local', 1, 1)");
            for (int i = 0; i < 200; ++i) {
                const std::string macro = newId(), n = std::to_string(i);
                db->exec("INSERT INTO macros(id, name, created_at, modified_at) VALUES ('" + macro + "', 'macro " + n + "', 1, 1)");
                db->exec("INSERT INTO macro_steps(macro_id, position, kind, text) VALUES ('" + macro + "', 0, 'text', 'echo " + n + "')");
                const std::string what = i % 2 == 0 ? "'macro', '" + macro + "', '', 0" : "'text', NULL, 'uptime " + n + "', 1";
                db->exec("INSERT INTO macro_buttons(id, label, session_id, action, macro_id, send_text, append_enter, sort_order, created_at, modified_at) VALUES ('" + newId() +
                         "', 'button " + n + "', " + (i % 10 == 0 ? "'" + session + "'" : "NULL") + ", " + what + ", " + std::to_string(200 - i) + ", 5, 6)");
            }
            for (int i = 0; i < 200; ++i) {
                before << QString::fromStdString(db->queryText("SELECT id || '|' || label || '|' || coalesce(session_id, '') || '|' || action || '|' || coalesce(macro_id, '') || '|' || "
                                                                "send_text || '|' || append_enter || '|' || created_at || '|' || modified_at FROM macro_buttons ORDER BY sort_order LIMIT 1 OFFSET " +
                                                                std::to_string(i))
                                                     .value_or("?"));
            }
        }
        QElapsedTimer t;
        t.start();
        auto opened = SessionManager::open(path, std::make_shared<st::security::InMemoryCredentialStore>());
        const qint64 took = t.elapsed();
        QVERIFY2(opened.ok(), opened.ok() ? "" : opened.error().message.c_str());
        qInfo("a 1.1.0 database with 200 buttons and 200 macros opened in %lld ms", took);
#ifdef NDEBUG
        QVERIFY2(took <= 200, qPrintable(QString::number(took)));
#endif
        auto& mine = *opened.value();
        QStringList after;
        for (const auto& b : mine.listButtons().value()) {
            QCOMPARE(b.folderId, std::string(kButtonBarFolderId));
            QCOMPARE(b.target, CommandTarget::Active);
            after << QString::fromStdString(b.id + "|" + b.label + "|" + b.sessionId.value_or("") + "|" + toDb(b.action) + "|" + b.macroId.value_or("") + "|" + b.sendText + "|" +
                                            (b.appendEnter ? "1" : "0") + "|" + std::to_string(b.createdAt) + "|" + std::to_string(b.modifiedAt));
        }
        QCOMPARE(after, before);
        QCOMPARE(mine.listMacros().value().size(), std::size_t(200));
        QCOMPARE(mine.listCommandFolders().value().size(), std::size_t(1));
        QCOMPARE(QString::fromStdString(mine.listCommandFolders().value()[0].name), QStringLiteral("Button Bar"));
    }

    void foldersHoldTheirCommandsInOrder() {
        const auto ops = m().createCommandFolder("  Ops ").value();
        QCOMPARE(QString::fromStdString(ops.name), QStringLiteral("Ops"));
        QVERIFY(!m().createCommandFolder("ops").ok());
        QVERIFY(!m().createCommandFolder("").ok());
        QVERIFY(!m().createCommandFolder("a\nb").ok());
        const auto a = command("a", "a", ops.id), b = command("b", "b", ops.id), x = command("x", "x");
        QCOMPARE(x.folderId, std::string(kButtonBarFolderId));
        const auto order = [&](const Id& folder) {
            QString out;
            for (const auto& b2 : m().listButtons().value()) {
                if (b2.folderId == folder) out += QString::fromStdString(b2.label);
            }
            return out;
        };
        QVERIFY(m().placeCommands({x.id}, ops.id, 1).ok());
        QCOMPARE(order(ops.id), QStringLiteral("axb"));
        QVERIFY(m().placeCommands({b.id, a.id}, ops.id, 0).ok());
        QCOMPARE(order(ops.id), QStringLiteral("bax"));
        QVERIFY(m().placeCommands({b.id}, ops.id).ok());
        QCOMPARE(order(ops.id), QStringLiteral("axb"));
        QVERIFY(!m().placeCommands({newId()}, ops.id).ok());
        QCOMPARE(order(ops.id), QStringLiteral("axb"));  // all or nothing
        const auto third = m().createCommandFolder("Third").value();
        QVERIFY(m().orderCommandFolders({third.id, ops.id, kButtonBarFolderId}).ok());
        QCOMPARE(QString::fromStdString(m().listCommandFolders().value()[0].name), QStringLiteral("Third"));
        QVERIFY(!m().orderCommandFolders({third.id}).ok());
        QVERIFY(m().renameCommandFolder(third.id, "Last").ok());
        QVERIFY(!m().renameCommandFolder(third.id, "OPS").ok());
        QVERIFY(m().deleteCommandFolder(ops.id, third.id).ok());  // its commands are kept
        QCOMPARE(order(third.id), QStringLiteral("axb"));
        QVERIFY(m().deleteCommandFolder(third.id, std::nullopt).ok());  // with its commands
        QVERIFY(m().listButtons().value().empty());
        QVERIFY(m().deleteCommandFolder(kButtonBarFolderId, std::nullopt).ok());
        QVERIFY(!command("first", "again").folderId.empty());  // a folder is made when there is none
        QCOMPARE(m().listCommandFolders().value().size(), std::size_t(1));
    }

    void aCommandMayHaveSeveralLines() {
        Recorder peer;
        const PaneId p = open(peer.port(), "device");
        QVERIFY(p != kNoId);
        const auto b = command("config", "conf t\ninterface Gi0/1\r\nexit");
        QVERIFY(!b.id.empty());
        m_window->buttonBar()->trigger(b);
        QTRY_COMPARE(peer.received(), QByteArray("conf t\rinterface Gi0/1\rexit\r"));
        auto bad = b;
        bad.sendText = "a\x1b[A";
        QVERIFY(!m().updateButton(bad).ok());
    }

    // ------------------------------------------------------------------------------------------------- targets

    void beyondTheActivePaneTheTargetsAreShown_data() {
        QTest::addColumn<int>("target");
        QTest::addColumn<int>("checked");
        QTest::newRow("choose") << static_cast<int>(CommandTarget::Choose) << 1;
        QTest::newRow("window") << static_cast<int>(CommandTarget::Window) << 2;
        QTest::newRow("all") << static_cast<int>(CommandTarget::AllWindows) << 3;
    }
    void beyondTheActivePaneTheTargetsAreShown() {
        QFETCH(int, target);
        QFETCH(int, checked);
        Recorder one, two, three;
        const PaneId a = open(one.port(), "one");
        const PaneId b = open(two.port(), "two");
        MainWindow* second = m_window->app().newWindow();
        const PaneId d = open(three.port(), "three", second);
        QVERIFY(a != kNoId && b != kNoId && d != kNoId);
        const auto cmd = command("who", "who", {}, static_cast<CommandTarget>(target));
        bool seen = false;
        const auto answer = [&](bool accept) {
            QTimer::singleShot(0, this, [&, accept] {
                auto* dialog = qobject_cast<TargetDialog*>(QApplication::activeModalWidget());
                if (dialog == nullptr) return;
                seen = true;
                QCOMPARE(static_cast<int>(dialog->chosen().size()), checked);
                QCOMPARE(dialog->list()->count(), 3);
                QCOMPARE(dialog->warning()->isVisible(), checked > 1);
                QVERIFY(!dialog->sendButton()->isDefault());
                if (accept) dialog->accept();
                else dialog->reject();
            });
        };
        c().setActiveWindow(m_window->windowId());
        answer(false);
        m_window->buttonBar()->trigger(cmd);
        QVERIFY(seen);
        QTest::qWait(100);
        QVERIFY(one.received().isEmpty() && two.received().isEmpty() && three.received().isEmpty());  // cancelled: nobody got it
        answer(true);
        m_window->buttonBar()->trigger(cmd);
        QTRY_COMPARE(two.received(), QByteArray("who\r"));  // the active pane of the first window
        QTest::qWait(100);
        QCOMPARE(one.received(), checked >= 2 ? QByteArray("who\r") : QByteArray());
        QCOMPARE(three.received(), checked >= 3 ? QByteArray("who\r") : QByteArray());
    }

    // Panes of one tab: every line of the list says which session it is.
    void theListNamesTheSessions() {
        Recorder one, two;
        const PaneId a = open(one.port(), "left device");
        QVERIFY(a != kNoId);
        SavedSession s;
        s.name = "right device";
        s.protocol = Protocol::RawTcp;
        s.raw.host = "127.0.0.1";
        s.raw.port = two.port();
        QVERIFY(c().openSaved(QString::fromStdString(m().createSession(s).value().id), Placement::NewPane).has_value());
        QTRY_COMPARE(c().livePanes().size(), std::size_t(2));
        const auto panes = c().livePanes();
        QVERIFY2(panes[0].second.startsWith(QStringLiteral("left device")), qPrintable(panes[0].second));
        QVERIFY2(panes[1].second.startsWith(QStringLiteral("right device")), qPrintable(panes[1].second));
    }

    void aSessionsCommandStaysWithItsSession() {
        Recorder one, two;
        const PaneId a = open(one.port(), "one");
        MacroButton b;
        b.label = "only here";
        b.sendText = "x";
        b.sessionId = ws().pane(a)->savedSessionId;
        b = m().createButton(b).value();
        QTRY_VERIFY(labels(m_window->buttonBar()).contains(QStringLiteral("only here")));
        (void)open(two.port(), "two");
        QTRY_VERIFY(!labels(m_window->buttonBar()).contains(QStringLiteral("only here")));
        show(ActionId::ToggleCommandManager);
        CommandPanel* panel = m_window->commandPanel();
        QVERIFY(panel->select(b.id));
        QVERIFY(!panel->runButton()->isEnabled());
        panel->runCurrent();
        QTest::qWait(100);
        QVERIFY(one.received().isEmpty() && two.received().isEmpty());
    }

    // -------------------------------------------------------------------------------------- the Command Manager

    void theDockShowsRunsAndFilters() {
        Recorder peer;
        QVERIFY(open(peer.port(), "device") != kNoId);
        const auto ops = m().createCommandFolder("Ops").value();
        const auto a = command("disk space", "df -h", ops.id);
        (void)command("who is there", "who", ops.id);
        (void)command("top", "top");
        Macro macro;
        macro.name = "login steps";
        MacroStep s;
        s.text = "uname -a";
        s.appendEnter = true;
        macro.steps = {s};
        const auto stored = m().createMacro(macro).value();
        show(ActionId::ToggleCommandManager);
        QTRY_VERIFY(m_window->commandManagerDock()->isVisible());
        CommandPanel* panel = m_window->commandPanel();
        QTRY_COMPARE(panel->tree()->topLevelItemCount(), 3);  // Button Bar, Ops, Macros
        QVERIFY(panel->select(a.id));
        QVERIFY(panel->runButton()->isEnabled());
        QTest::keyClick(panel->tree(), Qt::Key_Return);
        QTRY_COMPARE(peer.received(), QByteArray("df -h\r"));
        (void)peer.take();
        QVERIFY(panel->select(stored.id));
        panel->runButton()->click();
        QTRY_COMPARE(peer.received(), QByteArray("uname -a\r"));
        (void)peer.take();
        const auto visible = [&] {
            QStringList out;
            for (int i = 0; i < panel->tree()->topLevelItemCount(); ++i) {
                const auto* f = panel->tree()->topLevelItem(i);
                for (int k = 0; k < f->childCount(); ++k) {
                    if (!f->isHidden() && !f->child(k)->isHidden()) out << f->child(k)->text(0);
                }
            }
            return out;
        };
        QCOMPARE(visible().size(), 4);
        panel->filter()->setText(QStringLiteral("DF"));  // by text
        QCOMPARE(visible(), QStringList{QStringLiteral("disk space")});
        panel->filter()->setText(QStringLiteral("ops"));  // by folder
        QCOMPARE(visible().size(), 2);
        panel->filter()->clear();
        QCOMPARE(visible().size(), 4);
    }

    void theDockChangesTheStore() {
        show(ActionId::ToggleCommandManager);
        CommandPanel* panel = m_window->commandPanel();
        panel->askName = [](const QString&, const QString&) { return std::optional(QStringLiteral("Network")); };
        const auto press = [](QMenu& in, const QString& text) {
            for (QAction* a : in.actions()) {
                if (a->text() == text) {
                    a->trigger();
                    return true;
                }
            }
            return false;
        };
        QMenu menu;
        panel->fillMenu(&menu);
        QVERIFY(press(menu, QStringLiteral("New Folder...")));
        QTRY_COMPARE(m().listCommandFolders().value().size(), std::size_t(2));
        const Id network = m().listCommandFolders().value()[1].id;
        const auto a = command("ping", "ping 10.0.0.1", network), b = command("route", "ip r");
        QTRY_VERIFY(panel->select(b.id));
        QMenu more;
        panel->fillMenu(&more);
        for (QAction* x : more.actions()) {
            if (x->menu() != nullptr) QVERIFY(press(*x->menu(), QStringLiteral("Network")));
        }
        QTRY_COMPARE(m().listButtons().value().back().folderId, network);
        QTRY_COMPARE(panel->tree()->topLevelItem(1)->childCount(), 2);  // the dock has caught up
        // A folder with commands asks what happens to them.
        int asked = 0;
        auto answer = CommandPanel::FolderAnswer::Cancel;
        panel->askDeleteFolder = [&](const QString& folder, int commands, bool canMove) {
            ++asked;
            [&] {
                QCOMPARE(folder, QStringLiteral("Network"));
                QCOMPARE(commands, 2);
                QVERIFY(canMove);
            }();
            return answer;
        };
        QTRY_VERIFY(panel->select(network));
        QTest::keyClick(panel->tree(), Qt::Key_Delete);
        QCOMPARE(asked, 1);
        QCOMPARE(m().listCommandFolders().value().size(), std::size_t(2));
        answer = CommandPanel::FolderAnswer::MoveCommands;
        QTest::keyClick(panel->tree(), Qt::Key_Delete);
        QTRY_COMPARE(m().listCommandFolders().value().size(), std::size_t(1));
        QCOMPARE(m().listButtons().value().size(), std::size_t(2));
        QTRY_VERIFY(panel->select(a.id));
        bool sure = false;
        panel->confirm = [&](const QString&) { return sure; };
        QTest::keyClick(panel->tree(), Qt::Key_Delete);
        QCOMPARE(m().listButtons().value().size(), std::size_t(2));
        sure = true;
        QTest::keyClick(panel->tree(), Qt::Key_Delete);
        QTRY_COMPARE(m().listButtons().value().size(), std::size_t(1));
    }

    // C1
    void aThousandCommandsFilterFast() {
        for (int f = 0; f < 50; ++f) {
            const auto folder = m().createCommandFolder("folder " + std::to_string(f)).value();
            for (int i = 0; i < 20; ++i) (void)command("command " + std::to_string(f * 20 + i), "show interface " + std::to_string(i), folder.id);
        }
        show(ActionId::ToggleCommandManager);
        CommandPanel* panel = m_window->commandPanel();
        QTRY_COMPARE(panel->tree()->topLevelItemCount(), 52);
        qint64 worst = 0;
        for (const QString& text : {QStringLiteral("c"), QStringLiteral("co"), QStringLiteral("com"), QStringLiteral("command 9"), QStringLiteral("interface 7"), QString()}) {
            QElapsedTimer t;
            t.start();
            panel->filter()->setText(text);
            QApplication::processEvents();
            worst = std::max(worst, t.elapsed());
        }
        qInfo("1,000 commands in 50 folders: one letter in the filter takes at most %lld ms", worst);
#ifdef NDEBUG
        QVERIFY2(worst <= 30, qPrintable(QString::number(worst)));
#endif
    }

    // C2
    void aCommandForFortyPanes() {
        std::vector<PaneId> panes;
        std::vector<std::unique_ptr<QSignalSpy>> sent;
        for (int i = 0; i < 40; ++i) {
            const auto p = c().openLoopback();
            QVERIFY(p.has_value());
            panes.push_back(*p);
        }
        QTRY_VERIFY(std::all_of(panes.begin(), panes.end(), [&](PaneId p) { return c().canSendTo(p); }));
        for (const PaneId p : panes) sent.push_back(std::make_unique<QSignalSpy>(c().terminal(p)->session(), &st::terminal::TerminalSession::outputReady));
        QElapsedTimer t;
        t.start();
        const auto report = c().sendText(QStringLiteral("show interfaces status\r"), QStringLiteral("a command"), panes);
        const double ms = static_cast<double>(t.nsecsElapsed()) / 1e6;
        QCOMPARE(report.sent, 40);
        for (const auto& spy : sent) QCOMPARE(spy->count(), 1);
        qInfo("a command for 40 panes was with every one of them after %.1f ms", ms);
#ifdef NDEBUG
        QVERIFY2(ms <= 10, qPrintable(QString::number(ms)));
#endif
    }

    // ------------------------------------------------------------------------------------------ button bars

    void everyWindowChoosesItsBars() {
        const auto ops = m().createCommandFolder("Ops").value();
        (void)command("uptime", "uptime");
        (void)command("disk", "df", ops.id);
        QTRY_COMPARE(labels(m_window->buttonBar()), QStringList{QStringLiteral("uptime")});
        QCOMPARE(m_window->buttonBars(), std::vector<std::string>{kButtonBarFolderId});
        m_window->setButtonBars({kButtonBarFolderId, ops.id});
        const auto shows = [&](MainWindow* w) {
            QStringList out;
            for (const auto* bar : w->findChildren<ButtonBar*>()) {
                if (bar->isVisible()) out += labels(bar);
            }
            out.sort();
            return out;
        };
        QTRY_COMPARE(shows(m_window.get()), QStringList({QStringLiteral("disk"), QStringLiteral("uptime")}));
        MainWindow* second = m_window->app().newWindow();
        QTRY_VERIFY(second->isVisible());
        second->setButtonBars({ops.id});
        QTRY_COMPARE(shows(second), QStringList{QStringLiteral("disk")});
        QCOMPARE(m_window->buttonBars().size(), std::size_t(2));  // the other one keeps its own
        // The choice is part of the stored window.
        WorkspaceSnapshot w;
        w.windows.emplace_back();
        w.windows.back().buttonBars = std::vector<std::string>{ops.id, kButtonBarFolderId};
        const auto back = workspaceFromJson(toJson(w));
        QVERIFY(back.has_value());
        QCOMPARE(back->windows[0].buttonBars, w.windows[0].buttonBars);
        const auto before = workspaceFromJson(R"({"version":2,"windows":[{"tabs":[]}]})");
        QVERIFY(before.has_value());
        QVERIFY(!before->windows[0].buttonBars.has_value());
        // A deleted folder takes its bar with it.
        QVERIFY(m().deleteCommandFolder(ops.id, std::nullopt).ok());
        QTRY_COMPARE(m_window->buttonBars(), std::vector<std::string>{kButtonBarFolderId});
        QTRY_VERIFY(second->buttonBars().empty());
    }

    // ----------------------------------------------------------------------------------------- command window

    void itSendsWhatAndWhere() {
        Recorder one, two, three;
        const PaneId a = open(one.port(), "one");
        const PaneId b = open(two.port(), "two");
        QVERIFY(a != kNoId && b != kNoId);
        MainWindow* second = m_window->app().newWindow();
        const PaneId d = open(three.port(), "three", second);
        QVERIFY(d != kNoId);
        c().setActiveWindow(m_window->windowId());
        show(ActionId::ToggleCommandWindow);
        CommandWindow* w = m_window->commandWindow();
        QTRY_VERIFY(w->isVisible());
        int warned = 0;
        w->confirmSeveral = [&](int n) {
            ++warned;
            return n > 1;
        };
        w->editor()->setPlainText(QStringLiteral("first\nsecond\nthird"));
        w->send();  // everything, to the active one
        QTRY_COMPARE(two.received(), QByteArray("first\rsecond\rthird\r"));
        (void)two.take();
        QCOMPARE(warned, 0);
        QTextCursor cursor = w->editor()->textCursor();
        cursor.setPosition(8);  // in "second"
        w->editor()->setTextCursor(cursor);
        w->setWhat(CommandWindow::What::Line);
        w->setTo(CommandWindow::To::Visible);  // the tab in front of each window
        QCOMPARE(w->sendButton()->text(), QStringLiteral("Send to 2 Session(s)"));
        QTest::keyClick(w->editor(), Qt::Key_Return, Qt::ControlModifier);
        QTRY_COMPARE(two.received(), QByteArray("second\r"));
        (void)two.take();
        QTRY_COMPARE(three.received(), QByteArray("second\r"));
        (void)three.take();
        QCOMPARE(warned, 1);
        QVERIFY(one.received().isEmpty());
        cursor.setPosition(0);
        cursor.setPosition(5, QTextCursor::KeepAnchor);
        w->editor()->setTextCursor(cursor);
        w->setWhat(CommandWindow::What::Selection);
        w->setTo(CommandWindow::To::All);
        w->enter()->setChecked(false);
        w->send();
        for (Recorder* r : {&one, &two, &three}) QTRY_COMPARE(r->received(), QByteArray("first"));
        for (Recorder* r : {&one, &two, &three}) (void)r->take();
        // Selected in Active Sessions.
        show(ActionId::ToggleActiveSessions);
        w->setTo(CommandWindow::To::Selected);
        m_window->activeSessions()->refresh();
        m_window->activeSessions()->selectPanes({a});
        QCOMPARE(w->targets(), std::vector<PaneId>{a});
        w->send();
        QTRY_COMPARE(one.received(), QByteArray("first"));
        (void)one.take();
        // Not confirmed: nothing is sent.
        w->confirmSeveral = [](int) { return false; };
        w->setTo(CommandWindow::To::All);
        w->send();
        QTest::qWait(100);
        QVERIFY(one.received().isEmpty() && two.received().isEmpty() && three.received().isEmpty());
        // A locked one is no target.
        c().locks().lockPanes({a}, SecureString("x"), true, {});
        QTRY_VERIFY(c().isLocked(a));
        QCOMPARE(w->targets().size(), std::size_t(2));
    }

    void theHistoryKeepsWhatWasSentButNoAnswers() {
        Recorder peer;
        const PaneId p = open(peer.port(), "device");
        QVERIFY(p != kNoId);
        show(ActionId::ToggleCommandWindow);
        CommandWindow* w = m_window->commandWindow();
        CommandHistory& history = m_window->app().commandHistory();
        for (const char* text : {"one", "two", "one", "typed-4713"}) {
            w->editor()->setPlainText(QString::fromLatin1(text));
            w->send();
        }
        QCOMPARE(history.entries(), QStringList({QStringLiteral("two"), QStringLiteral("one"), QStringLiteral("typed-4713")}));
        w->editor()->setPlainText(QStringLiteral("being written"));
        QTest::keyClick(w->editor(), Qt::Key_Up, Qt::ControlModifier);
        QCOMPARE(w->editor()->toPlainText(), QStringLiteral("typed-4713"));
        QTest::keyClick(w->editor(), Qt::Key_Up, Qt::ControlModifier);
        QCOMPARE(w->editor()->toPlainText(), QStringLiteral("one"));
        QTest::keyClick(w->editor(), Qt::Key_Down, Qt::ControlModifier);
        QTest::keyClick(w->editor(), Qt::Key_Down, Qt::ControlModifier);
        QCOMPARE(w->editor()->toPlainText(), QStringLiteral("being written"));
        peer.say("\r\nPassword: ");
        QTRY_VERIFY(c().terminal(p)->view()->visibleText().contains(QStringLiteral("Password:")));
        (void)peer.take();
        w->editor()->setPlainText(QStringLiteral("hunter2-4714"));
        w->send();
        QTRY_COMPARE(peer.received(), QByteArray("hunter2-4714\r"));
        (void)peer.take();  // it was the answer, so it is sent
        QVERIFY(!history.entries().contains(QStringLiteral("hunter2-4714")));
        peer.say("\r\nwelcome $ ");  // answered: the next one is a command again
        QTRY_VERIFY(c().terminal(p)->view()->visibleText().contains(QStringLiteral("welcome")));
        // Nowhere on disk, unless storing is switched on.
        c().saveWorkspace();
        history.flush();
        const auto onDisk = [&](const char* text) {
            QDirIterator it(m_dir.path(), QDir::Files, QDirIterator::Subdirectories);
            while (it.hasNext()) {
                QFile f(it.next());
                if (f.open(QIODevice::ReadOnly) && f.readAll().contains(text)) return true;
            }
            return false;
        };
        QVERIFY(!onDisk("typed-4713"));
        const QString file = m_data + QStringLiteral("/command-history.json");
        emit w->storeHistoryRequested(true);
        w->editor()->setPlainText(QStringLiteral("stored-4715"));
        w->send();
        history.flush();
        QVERIFY(onDisk("stored-4715") && !onDisk("hunter2-4714"));
        std::string why;
        QVERIFY2(st::platform::win::isUserOnlyFile(QDir::toNativeSeparators(file).toStdWString(), &why), why.c_str());
        // The next start has it; switching it off deletes the file.
        m_window.reset();
        openWindow();
        QVERIFY(m_window->app().commandHistory().entries().contains(QStringLiteral("stored-4715")));
        show(ActionId::ToggleCommandWindow);
        emit m_window->commandWindow()->storeHistoryRequested(false);
        QVERIFY(!QFileInfo::exists(file));
        QVERIFY(!onDisk("stored-4715"));
    }

    void keysGoOutAtOnceAndVisibly() {
        Recorder one, two;
        const PaneId a = open(one.port(), "one");
        const PaneId b = open(two.port(), "two");
        QVERIFY(a != kNoId && b != kNoId);
        show(ActionId::ToggleCommandWindow);
        CommandWindow* w = m_window->commandWindow();
        w->confirmSeveral = [](int) { return true; };
        w->setTo(CommandWindow::To::All);
        QVERIFY(!w->state()->isVisible());
        const auto start = [&] {
            if (w->immediate() && w->editor()->hasFocus()) return true;
            m_window->activateWindow();
            w->setImmediate(false);
            w->immediateButton()->click();
            return w->immediate() && w->editor()->hasFocus();
        };
        QTRY_VERIFY(start());
        QVERIFY(w->state()->isVisible() && w->state()->text().contains(QStringLiteral("2 session")));
        QTest::keyClicks(w->editor(), QStringLiteral("ls"));
        QTest::keyClick(w->editor(), Qt::Key_Return);
        QTest::keyClick(w->editor(), Qt::Key_C, Qt::ControlModifier);
        QTest::keyClick(w->editor(), Qt::Key_Up);
        const QByteArray keys = QByteArray("ls\r") + '\x03' + '\x1b' + "[A";
        QTRY_COMPARE(one.received(), keys);
        QTRY_COMPARE(two.received(), keys);
        (void)one.take();
        (void)two.take();
        QVERIFY(m_window->app().commandHistory().entries().isEmpty());
        // A password prompt in one of them: only the pane in front gets the keys.
        one.say("\r\nPassword: ");
        QTRY_VERIFY(c().terminal(a)->view()->visibleText().contains(QStringLiteral("Password:")));
        QTest::keyClicks(w->editor(), QStringLiteral("x"));
        QTRY_COMPARE(two.received(), QByteArray("x"));
        (void)two.take();
        QTest::qWait(100);
        QVERIFY(one.received().isEmpty());
        c().routeKeyboardInput(a, "\r");
        QTRY_COMPARE(one.received(), QByteArray("\r"));
        (void)one.take();
        // Esc is a key like any other; twice quickly, it ends the mode.
        QTest::keyClick(w->editor(), Qt::Key_Escape);
        QVERIFY(w->immediate());
        QTest::keyClick(w->editor(), Qt::Key_Escape);
        QVERIFY(!w->immediate() && !w->state()->isVisible());
        QTRY_COMPARE(two.received(), QByteArray("\x1b"));
        (void)two.take();
        // It ends with the focus, and with a lock.
        QTRY_VERIFY(start());
        c().terminal(b)->view()->setFocus();
        QTRY_VERIFY(!w->immediate());
        QTRY_VERIFY(start());
        c().locks().lockPanes({a}, SecureString("x"), true, {});
        QTRY_VERIFY(c().isLocked(a));
        QVERIFY(!w->immediate());
        (void)two.take();
        QTest::keyClicks(w->editor(), QStringLiteral("now it is text"));
        QTest::qWait(100);
        QVERIFY(two.received().isEmpty());
    }

    // ------------------------------------------------------------------------------------------ export, import

    void anImportShowsWhatItSendsAndRunsNothing() {
        Recorder peer;
        QVERIFY(open(peer.port(), "device") != kNoId);
        const auto ops = m().createCommandFolder("Ops").value();
        Macro macro;
        macro.name = "deploy";
        MacroStep s;
        s.text = "make deploy";
        s.appendEnter = true;
        macro.steps = {s};
        const auto stored = m().createMacro(macro).value();
        MacroButton run;
        run.label = "deploy now";
        run.action = ButtonAction::RunMacro;
        run.macroId = stored.id;
        run.folderId = ops.id;
        run.target = CommandTarget::AllWindows;
        QVERIFY(m().createButton(run).ok());
        (void)command("two lines", "echo a\necho b", ops.id, CommandTarget::Choose);
        const auto parsed = parseExport(exportSessions(m()));
        QVERIFY2(parsed.bundle.has_value(), parsed.error.c_str());
        QVERIFY(std::any_of(parsed.bundle->notes.begin(), parsed.bundle->notes.end(), [](const auto& n) { return n.find("ask for the panes") != std::string::npos; }));

        auto other = SessionManager::open(std::filesystem::path(m_dir.filePath(QStringLiteral("other%1.db").arg(m_counter)).toStdWString()),
                                          std::make_shared<st::security::InMemoryCredentialStore>());
        QVERIFY(other.ok());
        SessionImportDialog dialog(*other.value(), *parsed.bundle);
        QVERIFY(dialog.detail() != nullptr);
        QStringList details;
        for (int r = 0; r < dialog.table()->rowCount(); ++r) {
            dialog.table()->setCurrentCell(r, 1);
            details << dialog.detail()->toPlainText();
        }
        const QString all = details.join(QLatin1Char('\n'));
        QVERIFY2(all.contains(QStringLiteral("make deploy")) && all.contains(QStringLiteral("echo a\necho b")), qPrintable(all));
        const auto report = dialog.importNow();
        QVERIFY2(report.errors.empty(), report.errors.empty() ? "" : report.errors.front().c_str());
        QCOMPARE(report.buttons, 2);
        for (const auto& b : other.value()->listButtons().value()) QVERIFY(b.target == CommandTarget::Choose);  // never all windows by one click
        QCOMPARE(other.value()->listCommandFolders().value().size(), std::size_t(2));
        QTest::qWait(100);
        QVERIFY(peer.received().isEmpty());
        // A file of 1.1 (format 4) still works: its buttons go into the first folder.
        const QByteArray v4 =
            R"({"format":"securet-sessions","version":4,"folders":[],"sessions":[],"profiles":[],"macros":[],"buttons":[{"label":"old","action":"text","text":"ls","appendEnter":true}]})";
        const auto old = parseExport(v4);
        QVERIFY2(old.bundle.has_value(), old.error.c_str());
        QCOMPARE(applyImport(*other.value(), *old.bundle, planImport(*other.value(), *old.bundle)).buttons, 1);
        bool found = false;
        for (const auto& b : other.value()->listButtons().value()) found = found || (b.label == "old" && b.folderId == kButtonBarFolderId);
        QVERIFY(found);
    }

    // ' stands for the quotation mark: moc loses the class over some raw strings.
    void hostileCommandsAreRefused_data() {
        QTest::addColumn<QByteArray>("part");
        QTest::newRow("control character in a folder") << QByteArray("'commandFolders':['a\\u0007b']");
        QTest::newRow("a folder that is a number") << QByteArray("'commandFolders':[5]");
        QTest::newRow("a folder without a name") << QByteArray("'commandFolders':['']");
        QTest::newRow("folders that are no list") << QByteArray("'commandFolders':'x'");
        QTest::newRow("unknown target") << QByteArray("'buttons':[{'label':'x','action':'text','text':'a','target':'everyone'}]");
        QTest::newRow("control character in a command's folder") << QByteArray("'buttons':[{'label':'x','action':'text','text':'a','folder':'a\\u0001b'}]");
    }
    static QByteArray exportWith(QByteArray part) {
        return QByteArray("{'format':'securet-sessions','version':5,'folders':[],'sessions':[]," + part + "}").replace('\'', '"');
    }
    void hostileCommandsAreRefused() {
        QFETCH(QByteArray, part);
        QVERIFY(parseExport(exportWith("'commandFolders':['fine']")).bundle.has_value());
        QVERIFY(!parseExport(exportWith(part)).bundle.has_value());
    }
    void controlCharactersInACommandAreInvalid() {
        const auto parsed = parseExport(exportWith("'buttons':[{'label':'x','action':'text','text':'a\\u001b[A'}]"));
        QVERIFY(parsed.bundle.has_value());
        QCOMPARE(planImport(m(), *parsed.bundle).count(ImportPlan::Status::Invalid), 1);
    }
};

QTEST_MAIN(CommandsTest)
#include "test_commands.moc"
