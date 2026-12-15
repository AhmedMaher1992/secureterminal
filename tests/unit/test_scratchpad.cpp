// Phase 15 part 5: the scratchpad (docs/workspace/scratchpad.md). Files keep their line ends and mark, unsaved text is never
// lost without a question, nothing of the text is stored or logged, and no input meant for terminals reaches it.
#include <QAccessible>
#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QtTest>
#include <filesystem>

#include "app/Settings.h"
#include "security/InMemoryCredentialStore.h"
#include "security/SecureString.h"
#include "sessions/SessionManager.h"
#include "ui/ActiveSessionsPanel.h"
#include "ui/LockService.h"
#include "ui/MainWindow.h"
#include "ui/Scratchpad.h"
#include "ui/WindowManager.h"
#include "ui/WorkspaceController.h"
#include "ui/WorkspaceView.h"
#include "ui/terminal/TerminalView.h"
#include "workspace/WorkspaceState.h"

using namespace st::ui;
using namespace st::workspace;

class ScratchpadTest : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    std::unique_ptr<st::app::Settings> m_settings;
    std::unique_ptr<st::sessions::SessionManager> m_manager;
    std::unique_ptr<MainWindow> m_window;
    int m_counter = 0;

    WorkspaceController& c() { return m_window->controller(); }
    const Workspace& ws() { return c().workspace(); }
    QString file(const QString& name, const QByteArray& content) {
        const QString path = m_dir.filePath(QString::number(m_counter) + name);
        QFile f(path);
        if (f.open(QIODevice::WriteOnly)) f.write(content);
        return path;
    }
    static QByteArray bytes(const QString& path) {
        QFile f(path);
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("(cannot be read)");
    }
    // As typed: unlike setPlainText(), it counts as a change.
    static void write(Scratchpad* p, const QString& text) {
        p->editor()->selectAll();
        p->editor()->insertPlainText(text);
    }
    // A scratchpad whose questions are answered by the test.
    Scratchpad* pad(const QString& path = {}, Placement where = Placement::NewTab) {
        const auto pane = c().openScratchpad(path, where);
        Scratchpad* p = pane ? c().scratchpad(*pane) : nullptr;
        if (p != nullptr) {
            p->askUnsaved = [] { return Scratchpad::Answer::Cancel; };
            p->tell = [](const QString&) {};
        }
        return p;
    }

private slots:
    void initTestCase() { QAccessible::setActive(true); }
    void init() {
        const QString n = QString::number(++m_counter);
        m_settings = std::make_unique<st::app::Settings>(m_dir.filePath(n + QStringLiteral(".ini")));
        auto opened = st::sessions::SessionManager::open(std::filesystem::path(m_dir.filePath(n + QStringLiteral(".db")).toStdWString()),
                                                         std::make_shared<st::security::InMemoryCredentialStore>());
        QVERIFY(opened.ok());
        m_manager = std::move(opened).value();
        m_window = std::make_unique<MainWindow>(*m_settings);
        m_window->setDataDirectory(m_dir.path());
        m_window->setSessionManager(m_manager.get());
        m_window->resize(1000, 600);
        m_window->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
    }
    void cleanup() {
        for (const auto& tab : ws().tabs()) {
            for (const PaneId p : ws().paneOrder(tab->id)) {
                if (Scratchpad* s = c().scratchpad(p)) s->askUnsaved = [] { return Scratchpad::Answer::Discard; };
            }
        }
        m_window.reset();
        m_manager.reset();
        m_settings.reset();
    }

    void filesKeepTheirForm_data() {
        QTest::addColumn<QByteArray>("content");
        QTest::newRow("unix") << QByteArray("a\nb\n");
        QTest::newRow("windows") << QByteArray("a\r\nb\r\n");
        QTest::newRow("mark") << QByteArray("\xef\xbb\xbf" "a\r\nb");
        QTest::newRow("no end") << QByteArray("a\nb");
        QTest::newRow("empty") << QByteArray();
        QTest::newRow("letters") << QByteArray("N\xc3\xa4me \xe6\x97\xa5\xe6\x9c\xac\n");
    }
    void filesKeepTheirForm() {
        QFETCH(QByteArray, content);
        const QString path = file(QStringLiteral("form.txt"), content);
        Scratchpad* p = pad(path);
        QVERIFY(p != nullptr);
        QVERIFY(!p->isModified());
        QVERIFY(p->save());
        QCOMPARE(bytes(path), content);
        p->editor()->moveCursor(QTextCursor::Start);
        p->editor()->insertPlainText(QStringLiteral("x\ny"));
        QVERIFY(p->isModified());
        QVERIFY(p->title().endsWith(QLatin1Char('*')));
        QVERIFY(p->save());
        QVERIFY(!p->isModified());
        const bool crlf = content.contains("\r\n");
        QByteArray expected = content;
        expected.insert(content.startsWith("\xef\xbb\xbf") ? 3 : 0, crlf ? "x\r\ny" : "x\ny");
        QCOMPARE(bytes(path), expected);
    }

    void whatIsNotTextIsRefused() {
        QString why;
        QVERIFY(!decodeScratchpad(QByteArray("a\0b", 3), &why));
        QVERIFY(!why.isEmpty());
        QVERIFY(!decodeScratchpad(QByteArray("a\xff"), &why));
        QVERIFY(!decodeScratchpad(QByteArray(kMaxScratchpadBytes + 1, 'x'), &why));
        QVERIFY(decodeScratchpad(QByteArray(kMaxScratchpadBytes, 'x'), &why));
        // The tab opens empty and without the path, so saving cannot damage the file.
        const QString path = file(QStringLiteral("binary.txt"), QByteArray("a\0b", 3));
        Scratchpad* p = pad(path);
        QVERIFY(p != nullptr && p->path().isEmpty() && p->editor()->toPlainText().isEmpty());
        QCOMPARE(bytes(path), QByteArray("a\0b", 3));
    }

    void aChangeByAnotherProgramIsNotOverwrittenSilently() {
        const QString path = file(QStringLiteral("shared.txt"), "one");
        Scratchpad* p = pad(path);
        QTest::qWait(30);
        QFile other(path);
        QVERIFY(other.open(QIODevice::WriteOnly));
        other.write("theirs");
        other.close();
        write(p, QStringLiteral("mine"));
        int asked = 0;
        p->askOverwriteChanged = [&] {
            ++asked;
            return false;
        };
        QVERIFY(!p->save());
        QCOMPARE(asked, 1);
        QCOMPARE(bytes(path), QByteArray("theirs"));
        p->askOverwriteChanged = [] { return true; };
        QVERIFY(p->save());
        QCOMPARE(bytes(path), QByteArray("mine"));
        QVERIFY(p->save());  // our own save is no change by another program
    }

    void aFailedSaveKeepsTheTextAndTheQuestion() {
        Scratchpad* p = pad();
        write(p, QStringLiteral("notes"));
        QString told;
        p->tell = [&](const QString& problem) { told = problem; };
        p->askPath = [this](const QString&) { return m_dir.filePath(QStringLiteral("no-such-folder/x.txt")); };
        QVERIFY(!p->save());
        QVERIFY(!told.isEmpty());
        QVERIFY(p->isModified() && p->path().isEmpty());
        p->askPath = [](const QString&) { return QString(); };  // cancelled
        QVERIFY(!p->save());
        QCOMPARE(p->editor()->toPlainText(), QStringLiteral("notes"));
    }

    // Every way to close asks; Cancel keeps the text, also when the program should end.
    void unsavedTextIsNeverLostWithoutAQuestion() {
        Scratchpad* p = pad();
        const PaneId pane = ws().activePane();
        (void)c().openLoopback();
        write(p, QStringLiteral("notes"));
        int asked = 0;
        auto answer = Scratchpad::Answer::Cancel;
        p->askUnsaved = [&] {
            ++asked;
            return answer;
        };
        c().closePane(pane);
        c().closeTab(ws().pane(pane)->tab);
        c().closeAllTabs(m_window->windowId());
        c().closeOtherTabs(ws().activeTabId());
        QVERIFY(ws().pane(pane) != nullptr);
        QVERIFY(!m_window->app().quit());
        m_window->close();
        QVERIFY(m_window->isVisible());
        QVERIFY(asked >= 5);
        QCOMPARE(c().scratchpad(pane)->editor()->toPlainText(), QStringLiteral("notes"));
        // In a second window: the window stays with its text.
        answer = Scratchpad::Answer::Save;
        const QString path = m_dir.filePath(QStringLiteral("saved-%1.txt").arg(m_counter));
        p->askPath = [&](const QString&) { return path; };
        c().closePane(pane);
        QVERIFY(ws().pane(pane) == nullptr);
        QCOMPARE(bytes(path), QByteArray("notes"));
    }

    void anUnchangedScratchpadClosesAtOnce() {
        Scratchpad* p = pad();
        p->askUnsaved = [] {
            qFatal("no question expected");
            return Scratchpad::Answer::Cancel;
        };
        c().closePane(ws().activePane());
        QCOMPARE(ws().paneCount(), size_t(0));
    }

    void finding() {
        Scratchpad* p = pad();
        p->editor()->setPlainText(QStringLiteral("alpha Beta\nbeta\nalpha"));
        p->setFocus();
        m_window->action(ActionId::Find)->trigger();
        QVERIFY(p->isFindOpen());
        p->findEdit()->setText(QStringLiteral("beta"));
        QVERIFY(p->findNext());
        QCOMPARE(p->editor()->textCursor().selectedText(), QStringLiteral("Beta"));
        QVERIFY(p->findNext());
        QCOMPARE(p->editor()->textCursor().blockNumber(), 1);
        QVERIFY(p->findNext());  // from the top again
        QCOMPARE(p->editor()->textCursor().blockNumber(), 0);
        QVERIFY(!p->findStatus()->text().isEmpty());
        QVERIFY(p->findNext(false));
        QCOMPARE(p->editor()->textCursor().blockNumber(), 1);
        p->findEdit()->setText(QStringLiteral("gamma"));
        QVERIFY(!p->findNext());
        QCOMPARE(p->findStatus()->text(), QStringLiteral("Not found"));
        QTest::keyClick(p->findEdit(), Qt::Key_Escape);
        QVERIFY(!p->isFindOpen());
    }

    // It is a pane: it splits, moves between windows and keeps its text and undo.
    void itMovesLikeAnyPane() {
        Scratchpad* p = pad();
        const PaneId pane = ws().activePane();
        QTest::keyClicks(p->editor(), QStringLiteral("typed"));
        (void)c().openLoopback(Placement::NewPane);
        QVERIFY(c().movePaneToNewWindow(pane));
        QCOMPARE(m_window->app().windows().size(), size_t(2));
        QCOMPARE(c().scratchpad(pane), p);  // the same widget
        QTRY_VERIFY(p->isVisible());
        QCOMPARE(p->window(), static_cast<QWidget*>(m_window->app().windowOfPane(pane)));
        QCOMPARE(p->editor()->toPlainText(), QStringLiteral("typed"));
        p->editor()->undo();
        QVERIFY(p->editor()->toPlainText().isEmpty());
        QVERIFY(c().tabMarks(ws().pane(pane)->tab).document);  // not "waiting to connect"
        QVERIFY(!c().canClone(pane));
        QVERIFY(!c().canReconnect(pane));
        QVERIFY(!c().canDisconnect(pane));
    }

    void noInputForTerminalsReachesIt() {
        Scratchpad* p = pad();
        const PaneId pane = ws().activePane();
        const PaneId terminal = c().openLoopback().value();
        for (const BroadcastMode mode : {BroadcastMode::EntireWorkspace, BroadcastMode::AllWindows}) {
            c().setBroadcastMode(mode);
            c().routeKeyboardInput(terminal, "broadcast");
        }
        c().setBroadcastMode(BroadcastMode::Disabled);
        c().routeKeyboardInput(pane, "routed");
        c().routePasteInput(pane, QStringLiteral("routed"));
        QCOMPARE(c().sendButtonText(QStringLiteral("button"), true, {pane}), 0);
        for (const auto& [live, title] : c().livePanes()) QVERIFY(live != pane);
        QVERIFY(p->editor()->toPlainText().isEmpty());
        m_window->action(ActionId::ToggleActiveSessions)->trigger();
        m_window->activeSessions()->refresh();
        QCOMPARE(m_window->activeSessions()->model()->rowCount(), 1);  // only the terminal
    }

    // The stored workspace and snapshots hold the path of the file, never a word of the text.
    void onlyThePathIsStored() {
        const QString path = file(QStringLiteral("kept.txt"), "from the file");
        Scratchpad* kept = pad(path);
        kept->editor()->appendPlainText(QStringLiteral("UNSAVED-WORDS"));
        Scratchpad* fresh = pad();
        write(fresh, QStringLiteral("NEVER-SAVED-WORDS"));
        const std::string json = toJson(c().snapshotWorkspace());
        QVERIFY(json.find("kept.txt") != std::string::npos);
        QVERIFY(json.find("WORDS") == std::string::npos);
        QVERIFY(c().saveWorkspace());
        const auto stored = m_manager->loadWorkspaceState();
        QVERIFY(stored.ok() && stored.value() && stored.value()->find("WORDS") == std::string::npos);
        auto snapshot = workspaceFromJson(json);
        QVERIFY(snapshot.has_value());
        QCOMPARE(snapshot->tabCount(), 1);  // the one that was never saved has nothing to bring back
        kept->askUnsaved = fresh->askUnsaved = [] { return Scratchpad::Answer::Discard; };
        c().closeAllTabs(m_window->windowId());
        const auto report = c().openSnapshot(std::move(*snapshot));
        QCOMPARE(report.panes, 1);
        Scratchpad* back = c().scratchpad(ws().activePane());
        QVERIFY(back != nullptr);
        QCOMPARE(back->editor()->toPlainText(), QStringLiteral("from the file"));
        QCOMPARE(back->path(), path);
    }

    void aLockHidesItsText() {
        Scratchpad* p = pad();
        const PaneId pane = ws().activePane();
        p->editor()->setPlainText(QStringLiteral("PAD-SECRET"));
        p->editor()->document()->setModified(true);
        c().locks().setHashForTesting([](std::string_view password, const std::vector<std::uint8_t>&) { return std::vector<std::uint8_t>(password.begin(), password.end()); });
        bool done = false;
        c().locks().lockPanes({pane}, st::security::SecureString("x"), true, [&](const QString& problem) { done = problem.isEmpty(); });
        QTRY_VERIFY(done);
        QVERIFY(!p->isVisible());
        QVERIFY(p->editor()->toPlainText().isEmpty());  // out of reach for UI Automation, too
        QVERIFY(p->isModified());
        QTest::keyClicks(p->editor(), QStringLiteral("typed"));
        QVERIFY(!p->save());
        c().closePane(pane);
        QVERIFY(ws().pane(pane) != nullptr);
        done = false;
        c().locks().unlock(LockScope::Pane, pane, st::security::SecureString("x"), [&](const QString& problem) { done = problem.isEmpty(); });
        QTRY_VERIFY(done);
        QVERIFY(p->isVisible());
        QCOMPARE(p->editor()->toPlainText(), QStringLiteral("PAD-SECRET"));
        QVERIFY(p->isModified());
    }

    // N1: 5 MiB opened in 500 ms, a letter at its end in 16 ms (Release).
    void aLargeFileIsUsable() {
        QByteArray content;
        while (content.size() < kMaxScratchpadBytes - 100) content += "2026-12-15 12:00:00 host-01 service: a line of an ordinary log file\n";
        const QString path = file(QStringLiteral("large.txt"), content);
        QElapsedTimer t;
        t.start();
        Scratchpad* p = pad(path);
        const double opened = static_cast<double>(t.nsecsElapsed()) / 1e6;
        QVERIFY(p != nullptr && !p->path().isEmpty());
        p->editor()->moveCursor(QTextCursor::End);
        QApplication::processEvents();
        std::vector<double> letters;
        for (int i = 0; i < 50; ++i) {
            t.restart();
            QTest::keyClick(p->editor(), Qt::Key_A);
            QApplication::processEvents();
            letters.push_back(static_cast<double>(t.nsecsElapsed()) / 1e6);
        }
        std::ranges::sort(letters);
        qInfo("5 MB: opened in %.0f ms; a letter at its end: median %.1f ms, longest %.1f ms", opened, letters[25], letters.back());
#ifdef NDEBUG
        QVERIFY2(opened <= 500.0 && letters[25] <= 16.0, qPrintable(QStringLiteral("%1 / %2").arg(opened).arg(letters[25])));
#endif
        p->editor()->document()->setModified(false);
    }
};

QTEST_MAIN(ScratchpadTest)
#include "test_scratchpad.moc"
