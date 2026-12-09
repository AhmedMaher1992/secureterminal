// Phase 10 part 6: macros, the recorder and the button bar in the application, against raw TCP peers on loopback.
// A macro writes only to the pane it runs in; it does not start, and stops, while a file transfer owns the pane; a
// credential step sends the pane's own saved secret after the unencrypted-connection question; the recorder never
// captures what is typed at a password prompt and nothing is saved before the review; the bar shows global buttons and
// the active session's, is reachable from the command palette, and reaches other panes only through an explicit choice
// that shows the broadcast warning.
#include <QApplication>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QtTest>
#include <filesystem>
#include <mutex>

#include "app/Settings.h"
#include "conn_fixture.h"
#include "security/InMemoryCredentialStore.h"
#include "sessions/SessionManager.h"
#include "terminal/TerminalSession.h"
#include "ui/ActiveTerminal.h"
#include "ui/ButtonBar.h"
#include "ui/CommandPalette.h"
#include "ui/MacroDialogs.h"
#include "ui/MacroRunner.h"
#include "ui/MainWindow.h"
#include "ui/ShortcutRegistry.h"
#include "ui/TerminalTransfer.h"
#include "ui/WorkspaceController.h"
#include "ui/WorkspaceView.h"

using namespace st::ui;
using namespace st::workspace;
using namespace conntest;
using st::sessions::ButtonAction;
using st::sessions::Macro;
using st::sessions::MacroButton;
using st::sessions::MacroStep;
using st::sessions::MacroStepKind;
using st::sessions::SavedSession;
using st::sessions::SessionManager;

namespace {

/// A remote end on loopback: optional greeting, then replies sent once each, in order, when what it received so far
/// contains the trigger. Everything received is kept.
class Remote {
public:
    explicit Remote(QByteArray greeting = {}, std::vector<std::pair<QByteArray, QByteArray>> rules = {})
        : m_greeting(std::move(greeting)), m_rules(std::move(rules)),
          m_peer([this](net::SocketHandle s, TcpPeer& p) { run(s, p); }) {}
    [[nodiscard]] std::uint16_t port() const { return m_peer.port(); }
    [[nodiscard]] QByteArray received() {
        std::lock_guard lock(m_mutex);
        return m_got;
    }

private:
    void run(net::SocketHandle s, TcpPeer& p) {
        if (!m_greeting.isEmpty()) p.sendAll(s, m_greeting);
        std::size_t next = 0;
        char buffer[4096];
        while (!p.stopping()) {
            net::IoStatus io = net::IoStatus::Ok;
            const long n = net::recvSome(s, buffer, sizeof buffer, io);
            if (io == net::IoStatus::Closed || io == net::IoStatus::Error) break;
            if (n > 0) {
                std::lock_guard lock(m_mutex);
                m_got.append(buffer, n);
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            while (next < m_rules.size()) {
                bool hit = false;
                {
                    std::lock_guard lock(m_mutex);
                    hit = m_got.contains(m_rules[next].first);
                }
                if (!hit) break;
                p.sendAll(s, m_rules[next].second);
                ++next;
            }
        }
    }
    QByteArray m_greeting;
    std::vector<std::pair<QByteArray, QByteArray>> m_rules;
    std::mutex m_mutex;
    QByteArray m_got;
    TcpPeer m_peer;  // last: its thread uses the members above
};

MacroStep text(const std::string& t, bool enter = true) {
    MacroStep s;
    s.kind = MacroStepKind::SendText;
    s.text = t;
    s.appendEnter = enter;
    return s;
}
MacroStep wait(const std::string& p, int ms = 5000) {
    MacroStep s;
    s.kind = MacroStepKind::WaitFor;
    s.text = p;
    s.timeoutMs = ms;
    return s;
}
MacroStep credential() {
    MacroStep s;
    s.kind = MacroStepKind::SendCredential;
    s.appendEnter = true;
    return s;
}
Macro macro(const std::string& name, std::vector<MacroStep> steps) {
    Macro m;
    m.name = name;
    m.steps = std::move(steps);
    return m;
}

SavedSession rawSaved(const std::string& name, std::uint16_t port) {
    SavedSession s;
    s.name = name;
    s.protocol = st::sessions::Protocol::RawTcp;
    s.raw.host = "127.0.0.1";
    s.raw.port = port;
    return s;
}

QString screenText(ActiveTerminal* t) {
    QString all;
    const auto& term = t->session()->terminal();
    for (int r = 0; r < term.rows(); ++r) {
        std::string row;
        for (const auto& c : term.screen().row(r).cells) {
            if (!c.isContinuation()) st::term::appendCellText(row, c, term.clusters());
        }
        all += QString::fromStdString(row).trimmed() + QLatin1Char('\n');
    }
    return all;
}

}  // namespace

class MacroUiTest : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    std::shared_ptr<st::security::InMemoryCredentialStore> m_store;
    std::unique_ptr<SessionManager> m_manager;
    int m_counter = 0;

    std::optional<PaneId> openRaw(WorkspaceController& c, std::uint16_t port) {
        st::conn::RawTcpConfig raw;
        raw.endpoint.host = "127.0.0.1";
        raw.endpoint.port = port;
        const auto pane = c.openRawTcp(raw);
        if (!pane || !QTest::qWaitFor([&] { return c.terminal(*pane)->status() == PaneStatus::Running; }, 10000)) return std::nullopt;
        return pane;
    }
    std::optional<PaneId> openSaved(WorkspaceController& c, const std::string& id) {
        const auto pane = c.openSaved(QString::fromStdString(id));
        if (!pane || !QTest::qWaitFor([&] { return c.terminal(*pane)->status() == PaneStatus::Running; }, 10000)) return std::nullopt;
        return pane;
    }
    static void close(WorkspaceController& c) {
        c.shutdown();
        c.destroyAllTerminals();
    }

private slots:
    void init() {
        m_store = std::make_shared<st::security::InMemoryCredentialStore>();
        const auto path = std::filesystem::path(m_dir.path().toStdWString()) / (L"u" + std::to_wstring(++m_counter) + L".db");
        m_manager = std::move(SessionManager::open(path, m_store)).value();
    }
    void cleanup() { m_manager.reset(); }

    // The macro writes to its own pane only, in order, waiting for the remote's output between steps.
    void aMacroRunsInItsOwnPaneOnly() {
        Remote a("$ ", {{"echo one", "one\r\nREADY $ "}});
        Remote b("$ ");
        WorkspaceController c;
        c.setSessionManager(m_manager.get());
        const auto pa = openRaw(c, a.port());
        const auto pb = openRaw(c, b.port());
        QVERIFY(pa && pb);
        QStringList refused;
        QCOMPARE(c.runMacro(macro("m", {text("echo one"), wait("READY"), text("two")}), {*pa}, &refused), 1);
        QTRY_VERIFY_WITH_TIMEOUT(c.macroRunner(*pa)->state() == MacroRunner::State::Done, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(a.received().contains("two"), 5000);
        QVERIFY(a.received().indexOf("echo one") < a.received().indexOf("two"));
        QTest::qWait(200);
        QVERIFY(b.received().isEmpty());  // the other pane got nothing
        QVERIFY(c.macroRunner(*pb) == nullptr);
        // One macro per pane at a time.
        QCOMPARE(c.runMacro(macro("w", {wait("never", 60000)}), {*pa}), 1);
        QCOMPARE(c.runMacro(macro("w2", {text("x")}), {*pa}, &refused), 0);
        QVERIFY(refused.last().contains("still running"));
        c.cancelMacro(*pa);
        QCOMPARE(c.macroRunner(*pa)->state(), MacroRunner::State::Cancelled);
        close(c);
    }

    // A file transfer owns the pane: a macro does not start, and a running one stops when a transfer starts.
    void fileTransfersAndMacrosNeverOverlap() {
        Remote a("$ ");
        WorkspaceController c;
        c.setSessionManager(m_manager.get());
        TerminalTransferDialogs d;
        d.pickFolder = [this] { return m_dir.path(); };
        c.setTransferDialogs(d);
        const auto pane = openRaw(c, a.port());
        QVERIFY(pane);
        QVERIFY(c.runMacro(macro("waits", {wait("never", 60000), text("late")}), {*pane}) == 1);
        c.terminal(*pane)->transfer()->receive(st::xfer::Kind::Zmodem);  // waits for a sender: the pane is in transfer mode
        QVERIFY(c.terminal(*pane)->transfer()->active());
        QCOMPARE(c.macroRunner(*pane)->state(), MacroRunner::State::Cancelled);
        QVERIFY(c.macroRunner(*pane)->statusText().contains("file transfer started"));
        QStringList refused;
        QCOMPARE(c.runMacro(macro("now", {text("typed")}), {*pane}, &refused), 0);
        QVERIFY(refused.value(0).contains("file transfer is running"));
        QCOMPARE(c.sendButtonText("button", true, {*pane}, &refused), 0);
        c.terminal(*pane)->transfer()->cancel();
        QTRY_VERIFY_WITH_TIMEOUT(!c.terminal(*pane)->transfer()->active(), 10000);
        QTest::qWait(200);
        QVERIFY(!a.received().contains("typed") && !a.received().contains("button") && !a.received().contains("late"));
        QCOMPARE(c.runMacro(macro("after", {text("after-transfer")}), {*pane}), 1);
        QTRY_VERIFY_WITH_TIMEOUT(a.received().contains("after-transfer"), 5000);
        close(c);
    }

    // A credential step sends the pane's own saved secret, after the question for unencrypted connections.
    void credentialStepsAskBeforeCleartext() {
        for (const bool accept : {false, true}) {
            Remote r("login: ", {{"operator", "Password: "}});
            const auto saved = m_manager->createSession(rawSaved(accept ? "accepts" : "declines", r.port())).value();
            QVERIFY(m_manager->setSecret(saved.id, st::security::SecureString("Macro-Secret-58")).ok());
            WorkspaceController c;
            c.setSessionManager(m_manager.get());
            QStringList asked;
            c.setCleartextSecretConfirmation([&](const QString& session, const QString& connection) {
                asked << session + " | " + connection;
                return accept;
            });
            const auto pane = openSaved(c, saved.id);
            QVERIFY(pane);
            QTRY_VERIFY_WITH_TIMEOUT(screenText(c.terminal(*pane)).contains("login:"), 5000);
            // A wait only sees output that arrives after the macro started: the macro starts at the login prompt.
            QCOMPARE(c.runMacro(macro("login", {text("operator"), wait("Password:"), credential(), text("whoami")}), {*pane}), 1);
            QTRY_VERIFY_WITH_TIMEOUT(!c.macroRunner(*pane)->running(), 10000);
            QCOMPARE(asked.size(), 1);
            QVERIFY(asked[0].contains("Raw TCP to 127.0.0.1"));
            if (accept) {
                QCOMPARE(c.macroRunner(*pane)->state(), MacroRunner::State::Done);
                QTRY_VERIFY_WITH_TIMEOUT(r.received().contains("whoami"), 5000);
                QVERIFY(r.received().contains("Macro-Secret-58"));
            } else {
                QCOMPARE(c.macroRunner(*pane)->state(), MacroRunner::State::Failed);
                QTest::qWait(200);
                QVERIFY(!r.received().contains("Macro-Secret-58"));
                QVERIFY(!r.received().contains("whoami"));
            }
            QVERIFY(!c.macroRunner(*pane)->statusText().contains("Macro-Secret"));
            close(c);
        }
    }

    // What the user types at a password prompt reaches the remote side but never the recording; the review shows every
    // step and nothing is saved before Save.
    void recordingSkipsSecretPromptsAndIsReviewed() {
        Remote r("$ ", {{"sudo -v\r", "[sudo] password for me: "}, {"hunter2-typed\r", "\r\n$ "}});
        st::app::Settings settings(m_dir.filePath("rec.ini"));
        MainWindow w(settings);
        w.setSessionManager(m_manager.get());
        WorkspaceController& c = w.controller();
        const auto pane = openRaw(c, r.port());
        QVERIFY(pane);
        w.updateActions();
        QVERIFY(w.action(ActionId::MacroRecord)->isEnabled());
        QVERIFY(!w.action(ActionId::MacroStopRecording)->isEnabled());
        w.action(ActionId::MacroRecord)->trigger();
        QVERIFY(c.isRecording());
        QVERIFY(w.workspaceView()->findChild<QWidget*>(QStringLiteral("recordBar"))->isVisibleTo(&w));
        c.routeKeyboardInput(*pane, "sudo -v\r");
        QTRY_VERIFY_WITH_TIMEOUT(screenText(c.terminal(*pane)).contains("password for me:"), 5000);
        for (const char* key : {"hunter2-typed", "\r"}) c.routeKeyboardInput(*pane, key);
        QTRY_VERIFY_WITH_TIMEOUT(r.received().contains("hunter2-typed"), 5000);  // the input itself still went to the pane
        QTRY_VERIFY_WITH_TIMEOUT(screenText(c.terminal(*pane)).count("$") >= 2, 5000);
        c.routeKeyboardInput(*pane, "uptime\r");
        MacroEditorDialog* review = nullptr;
        QStringList rows;
        QString note;
        bool savedBeforeReview = true;
        bool saved = false;
        connect(&w, &MainWindow::macroReviewShown, this, [&](MacroEditorDialog* dialog) {
            review = dialog;
            QTimer::singleShot(0, dialog, [&, dialog] {
                // Collect, then always close the dialog (a failed check here would leave exec() running).
                for (int i = 0; i < dialog->stepTable()->rowCount(); ++i) rows << dialog->stepTable()->item(i, 1)->text();
                note = dialog->noteLabel()->text();
                savedBeforeReview = !m_manager->listMacros().value().empty();
                dialog->setQuiet(true);
                saved = dialog->save();
                dialog->accept();
            });
        });
        w.action(ActionId::MacroStopRecording)->trigger();
        QVERIFY(review != nullptr);
        QVERIFY(!c.isRecording());
        QVERIFY(!savedBeforeReview);  // nothing is stored before the review
        QVERIFY2(note.contains("password"), qPrintable(note));
        QVERIFY(saved);
        QCOMPARE(rows, QStringList({"sudo -v", "uptime"}));
        const auto macros = m_manager->listMacros().value();
        QCOMPARE(macros.size(), std::size_t(1));
        for (const auto& s : macros[0].steps) QVERIFY(s.text.find("hunter2") == std::string::npos);
        close(c);
    }

    // Phase 11 review fix 4: the editor says while editing that a "Send saved password" step must directly follow a
    // wait step, and refuses to save such a macro with the same reason.
    void theEditorExplainsWhereASavedPasswordStepMayGo() {
        MacroEditorDialog editor(*m_manager, macro("blind", {text("su -"), credential()}), QString());
        editor.setQuiet(true);
        QVERIFY(!editor.hintLabel()->isHidden());
        QVERIFY2(editor.hintLabel()->text().contains("Step 2") && editor.hintLabel()->text().contains("Wait for"),
                 qPrintable(editor.hintLabel()->text()));
        QVERIFY(!editor.save());
        QVERIFY2(editor.lastError().contains("directly follow a wait step"), qPrintable(editor.lastError()));
        editor.setSteps({text("su -"), wait("Password:"), credential()});
        QVERIFY(editor.hintLabel()->isHidden());
        QVERIFY2(editor.save(), qPrintable(editor.lastError()));
        QVERIFY(m_manager->deleteMacro(editor.macro().id).ok());
    }

    // Phase 11 review fix 2: a prompt that echoes an asterisk per key ("[sudo] password for me: ***") stays secret until
    // Enter, Ctrl+C or Ctrl+D; none of the answer reaches the recording.
    void recordingStaysSecretWhileThePromptEchoes() {
        Remote r("$ ", {{"sudo -v\r", "[sudo] password for me: "}});
        st::app::Settings settings(m_dir.filePath("rec-echo.ini"));
        MainWindow w(settings);
        w.setSessionManager(m_manager.get());
        WorkspaceController& c = w.controller();
        const auto pane = openRaw(c, r.port());
        QVERIFY(pane);
        auto* session = c.terminal(*pane)->session();
        w.updateActions();
        w.action(ActionId::MacroRecord)->trigger();
        QVERIFY(c.isRecording());
        c.routeKeyboardInput(*pane, "sudo -v\r");
        QTRY_VERIFY_WITH_TIMEOUT(screenText(c.terminal(*pane)).contains("password for me:"), 5000);
        for (const char key : QByteArray("hunter2")) {
            c.routeKeyboardInput(*pane, QByteArray(1, key));
            session->feedNow("*");  // the server's echo
        }
        c.routeKeyboardInput(*pane, "\r");
        session->feedNow("\r\n$ ");
        c.routeKeyboardInput(*pane, "su -\r");
        session->feedNow("\r\nPassword: ");
        for (const char key : QByteArray("toor")) {
            c.routeKeyboardInput(*pane, QByteArray(1, key));
            session->feedNow("#");
        }
        c.routeKeyboardInput(*pane, "\x03");  // Ctrl+C ends the answer as well
        session->feedNow("\r\n$ ");
        c.routeKeyboardInput(*pane, "uptime\r");
        QStringList rows;
        connect(&w, &MainWindow::macroReviewShown, this, [&](MacroEditorDialog* dialog) {
            QTimer::singleShot(0, dialog, [&, dialog] {
                for (int i = 0; i < dialog->stepTable()->rowCount(); ++i) rows << dialog->stepTable()->item(i, 1)->text();
                dialog->reject();
            });
        });
        w.action(ActionId::MacroStopRecording)->trigger();
        QVERIFY2(rows.join('|').indexOf("unter2") < 0 && rows.join('|').indexOf("oor") < 0, qPrintable(rows.join('|')));
        QCOMPARE(rows, QStringList({"sudo -v", "su -", "uptime"}));
        close(c);
    }

    // Global buttons always, a session's buttons only while one of its panes is active; buttons and macros are palette
    // commands; a click acts on the active pane only.
    void theBarFollowsTheActiveSessionAndIsInThePalette() {
        Remote r1("$ ");
        Remote r2("$ ");
        const auto s1 = m_manager->createSession(rawSaved("one", r1.port())).value();
        const auto s2 = m_manager->createSession(rawSaved("two", r2.port())).value();
        const auto m = m_manager->createMacro(macro("Greet", {text("hello-from-macro")})).value();
        MacroButton global;
        global.label = "Uptime";
        global.sendText = "uptime-button";
        global.appendEnter = true;
        QVERIFY(m_manager->createButton(global).ok());
        MacroButton own;
        own.label = "Greet one";
        own.action = ButtonAction::RunMacro;
        own.macroId = m.id;
        own.sessionId = s1.id;
        QVERIFY(m_manager->createButton(own).ok());

        st::app::Settings settings(m_dir.filePath("bar.ini"));
        MainWindow w(settings);
        w.setSessionManager(m_manager.get());
        ButtonBar* bar = w.buttonBar();
        QVERIFY(bar != nullptr);
        auto labels = [bar] {
            QStringList out;
            for (QAction* a : bar->buttonActions()) out << a->text();
            return out;
        };
        QCOMPARE(labels(), QStringList({"Uptime"}));
        const auto p1 = openSaved(w.controller(), s1.id);
        QVERIFY(p1);
        QTRY_COMPARE_WITH_TIMEOUT(labels(), QStringList({"Uptime", "Greet one"}), 2000);
        const auto p2 = openSaved(w.controller(), s2.id);
        QVERIFY(p2);
        QTRY_COMPARE_WITH_TIMEOUT(labels(), QStringList({"Uptime"}), 2000);
        // Palette: the commands exist; invoking "Button: Uptime" sends to the active pane (s2) only.
        QStringList commands;
        for (QAction* a : w.paletteActions()) commands << a->text();
        QVERIFY(commands.contains("Button: Uptime"));
        QVERIFY(commands.contains("Macro: Run \"Greet\""));
        QVERIFY(commands.contains("Macro: Run \"Greet\" on Several Panes..."));
        QVERIFY(commands.contains("Macros: Start Recording"));
        CommandPalette palette(w.paletteActions(), &w);
        palette.setQuery("Button: Uptime");
        QVERIFY(palette.invokeCurrent());
        QTRY_VERIFY_WITH_TIMEOUT(r2.received().contains("uptime-button"), 5000);
        QVERIFY(!r1.received().contains("uptime-button"));
        // A new button appears without a restart.
        MacroButton later;
        later.label = "Later";
        later.sendText = "later";
        QVERIFY(m_manager->createButton(later).ok());
        QTRY_COMPARE_WITH_TIMEOUT(labels(), QStringList({"Uptime", "Later"}), 2000);
        close(w.controller());
    }

    // Other panes only through an explicit choice: the dialog starts with the active pane only, shows the broadcast
    // warning once more than one is chosen and defaults to Cancel; cancelling sends nothing anywhere.
    void severalPanesNeedAnExplicitChoiceWithTheWarning() {
        Remote r1("$ ");
        Remote r2("$ ");
        st::app::Settings settings(m_dir.filePath("many.ini"));
        MainWindow w(settings);
        w.setSessionManager(m_manager.get());
        const auto m = m_manager->createMacro(macro("Both", {text("to-each-pane")})).value();
        MacroButton b;
        b.label = "Both";
        b.action = ButtonAction::RunMacro;
        b.macroId = m.id;
        b = m_manager->createButton(b).value();
        auto& c = w.controller();
        const auto p1 = openRaw(c, r1.port());
        const auto p2 = openRaw(c, r2.port());
        QVERIFY(p1 && p2);

        TargetDialog dialog("the macro \"Both\"", c.livePanes(), c.workspace().activePane());
        QCOMPARE(dialog.list()->count(), 2);
        QCOMPARE(dialog.chosen(), std::vector<PaneId>{*p2});  // only the active pane at first
        QVERIFY(dialog.warning()->isHidden());
        dialog.list()->item(0)->setCheckState(Qt::Checked);
        QCOMPARE(dialog.chosen().size(), std::size_t(2));
        QVERIFY(!dialog.warning()->isHidden());
        QVERIFY(dialog.warning()->text().contains("Broadcast"));
        QCOMPARE(dialog.sendButton()->text(), QString("Send to 2 Panes"));
        QVERIFY(!dialog.sendButton()->isDefault());

        ButtonBar* bar = w.buttonBar();
        QTRY_VERIFY_WITH_TIMEOUT(!bar->visibleButtons().empty(), 2000);
        int asked = 0;
        bar->setTargetChooser([&](const QString&) -> std::optional<std::vector<PaneId>> {
            ++asked;
            return std::nullopt;  // cancelled
        });
        bar->triggerOnSeveral(bar->visibleButtons().front());
        QCOMPARE(asked, 1);
        QTest::qWait(200);
        QVERIFY(!r1.received().contains("to-each-pane") && !r2.received().contains("to-each-pane"));
        bar->trigger(bar->visibleButtons().front());  // a click: the active pane only, no question
        QCOMPARE(asked, 1);
        QTRY_VERIFY_WITH_TIMEOUT(r2.received().contains("to-each-pane"), 5000);
        QTest::qWait(200);
        QVERIFY(!r1.received().contains("to-each-pane"));
        QTRY_VERIFY_WITH_TIMEOUT(!c.macroRunner(*p2)->running(), 5000);
        bar->setTargetChooser([&](const QString&) -> std::optional<std::vector<PaneId>> {
            ++asked;
            return std::vector<PaneId>{*p1, *p2};
        });
        bar->runMacro(m.id, true);
        QCOMPARE(asked, 2);
        QTRY_VERIFY_WITH_TIMEOUT(r1.received().contains("to-each-pane"), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(r2.received().count("to-each-pane") == 2, 5000);
        close(c);
    }
};

QTEST_MAIN(MacroUiTest)
#include "test_macro_ui.moc"
