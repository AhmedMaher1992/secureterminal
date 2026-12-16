// Phase 15 part 5: locking (docs/security/locking.md). Every command that is refused is tried against a live connection
// whose peer records what it receives: while a pane is locked, nothing may arrive. What is hidden must be in no picture, in
// no accessible text and in no copy; the history and the log must be complete afterwards.
#include <QPlainTextEdit>
#include <QAccessible>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QDir>
#include <QDockWidget>
#include <QElapsedTimer>
#include <QLabel>
#include <QLineEdit>
#include <QMenuBar>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalSpy>
#include <QtTest>
#include <atomic>
#include <filesystem>
#include <mutex>

#include "app/Settings.h"
#include "conn_fixture.h"
#include "platform/windows/SlowHash.h"
#include "security/InMemoryCredentialStore.h"
#include "security/PasswordLock.h"
#include "sessions/SessionManager.h"
#include "terminal/TerminalSession.h"
#include "ui/ActiveSessionsPanel.h"
#include "ui/ActiveTerminal.h"
#include "ui/ButtonBar.h"
#include "ui/CommandWindow.h"
#include "ui/SendQueue.h"
#include "ui/TextFileDialogs.h"
#include "ui/LockService.h"
#include "ui/LockWidgets.h"
#include "ui/MacroDialogs.h"
#include "ui/MainWindow.h"
#include "ui/SessionBrowser.h"
#include "ui/WindowManager.h"
#include "ui/WorkspaceController.h"
#include "ui/WorkspaceView.h"
#include "ui/terminal/TerminalView.h"

using namespace st::ui;
using namespace st::workspace;
using namespace st::sessions;
using st::security::AttemptLimiter;
using st::security::PasswordLock;
using st::security::SecureString;

namespace {

constexpr const char* kPassword = "correct horse";
constexpr const char* kSecretText = "SECRET-OUTPUT-4711";

// A hash that takes no time (the real one is measured in theRealHashTakesItsTimeOnAnotherThread).
std::vector<std::uint8_t> quickHash(std::string_view password, const std::vector<std::uint8_t>& salt) {
    std::vector<std::uint8_t> out(64, 7);
    for (std::size_t i = 0; i < password.size(); ++i) {
        out[i % 63] = static_cast<std::uint8_t>(out[i % 63] * 31 + static_cast<std::uint8_t>(password[i]) + salt[i % salt.size()]);
    }
    out[63] = static_cast<std::uint8_t>(password.size());
    return out;
}

// Greets with a text, asks for mouse and focus reports, and records every byte it gets.
class RecordingPeer {
public:
    RecordingPeer()
        : m_peer([this](int, conntest::net::SocketHandle s, conntest::ParallelPeer&) {
              conntest::MultiPeer::sendAll(s, QByteArray(kSecretText) + "\r\n\x1b[?1000h\x1b[?1004h");
              char buffer[512];
              while (!m_stop) {
                  auto io = st::ssh::net::IoStatus::Ok;
                  const long n = st::ssh::net::recvSome(s, buffer, sizeof buffer, io);
                  if (io == st::ssh::net::IoStatus::Closed || io == st::ssh::net::IoStatus::Error) return;
                  if (n <= 0) {
                      QThread::msleep(2);
                      continue;
                  }
                  {
                      std::lock_guard l(m_mutex);
                      m_received.append(buffer, n);
                  }
                  if (QByteArray(buffer, n).contains("more")) {
                      QThread::msleep(400);  // the answer comes when the pane is locked
                      conntest::MultiPeer::sendAll(s, "ANSWER-WHILE-LOCKED\r\n");
                  }
              }
          }) {}
    ~RecordingPeer() { m_stop = true; }  // before m_peer waits for its threads
    int port() const { return m_peer.port(); }
    QByteArray received() {
        std::lock_guard l(m_mutex);
        return m_received;
    }

private:
    std::atomic<bool> m_stop{false};
    std::mutex m_mutex;
    QByteArray m_received;
    conntest::ParallelPeer m_peer;
};

}  // namespace

class LockTest : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    std::unique_ptr<st::app::Settings> m_settings;
    std::unique_ptr<SessionManager> m_manager;
    std::unique_ptr<MainWindow> m_window;
    std::int64_t m_now = 1000;
    int m_counter = 0;

    WorkspaceController& c() { return m_window->controller(); }
    const Workspace& ws() { return c().workspace(); }
    TerminalView* view(PaneId p) { return c().terminal(p)->view(); }
    PaneFrame* frame(PaneId p) {
        for (MainWindow* w : m_window->app().windows()) {
            if (PaneFrame* f = w->workspaceView()->frameFor(p)) return f;
        }
        return nullptr;
    }
    PaneId open(int port, const char* name) {
        SavedSession s;
        s.name = std::string(name) + std::to_string(++m_counter);
        s.protocol = Protocol::RawTcp;
        s.raw.host = "127.0.0.1";
        s.raw.port = port;
        m_window->openSavedSession(QString::fromStdString(m_manager->createSession(s).value().id));
        const PaneId p = ws().activePane();
        const bool shown = QTest::qWaitFor([&] { return ws().pane(p)->status == PaneStatus::Running && view(p)->visibleText().contains(QLatin1String(kSecretText)); }, 10000);
        return shown ? p : kNoId;
    }
    bool lock(LockScope scope, PaneId pane, bool hide, const char* password = kPassword) {
        bool done = false;
        const auto ready = [&](const QString& problem) { done = problem.isEmpty(); };
        LockService& locks = c().locks();
        if (scope == LockScope::Pane) locks.lockPanes({pane}, SecureString(password), hide, ready);
        else if (scope == LockScope::Window) locks.lockWindow(m_window->windowId(), SecureString(password), hide, ready);
        else locks.lockAll(SecureString(password), hide, ready);
        return QTest::qWaitFor([&] { return done; }, 5000);
    }
    QString unlock(LockScope scope, std::uint64_t id, const char* password) {
        QString out = QStringLiteral("(no answer)");
        bool done = false;
        c().locks().unlock(scope, id, SecureString(password), [&](const QString& problem) {
            out = problem;
            done = true;
        });
        (void)QTest::qWaitFor([&] { return done; }, 5000);
        return out;
    }
    // Everything a person or another part of the program could try on the pane.
    void tryEverything(PaneId p, PaneId other) {
        TerminalView* v = view(p);
        v->setFocus();
        QTest::keyClicks(v, QStringLiteral("typed"));
        QTest::keyClick(v, Qt::Key_Return);
        QTest::keyClick(v, Qt::Key_C, Qt::ControlModifier);
        QGuiApplication::clipboard()->setText(QStringLiteral("pasted"));
        v->paste();
        QTest::keyClick(v, Qt::Key_V, Qt::ControlModifier);
        QTest::mouseClick(v->viewport(), Qt::LeftButton, {}, QPoint(30, 30));
        QInputMethodEvent ime;
        ime.setCommitString(QStringLiteral("ime"));
        QApplication::sendEvent(v, &ime);
        for (const auto type : {QEvent::FocusOut, QEvent::FocusIn}) {
            QFocusEvent focus(type);
            QApplication::sendEvent(v, &focus);
        }
        c().routeKeyboardInput(p, "routed");
        c().routePasteInput(p, QStringLiteral("routed"));
        for (const BroadcastMode mode : {BroadcastMode::EntireWorkspace, BroadcastMode::AllWindows}) {
            c().setBroadcastMode(mode);
            c().routeKeyboardInput(other, "b");
        }
        c().setBroadcastMode(BroadcastMode::Disabled);
        QStringList refused;
        QCOMPARE(c().sendButtonText(QStringLiteral("button"), true, {p}, &refused), 0);
        Macro macro;
        macro.name = "m";
        macro.steps.resize(1);
        QCOMPARE(c().runMacro(macro, {p}, &refused), 0);
        QCOMPARE(refused.size(), 2);
        // Phase 16: a command, a text with a delay, and the command window, to everything and key by key.
        MacroButton command;
        command.label = "c";
        command.sendText = "command";
        command.appendEnter = true;
        command.target = CommandTarget::AllWindows;
        m_window->buttonBar()->setTargetChooser([&](const QString&) { return std::optional(std::vector<PaneId>{p}); });
        m_window->buttonBar()->trigger(command);
        command.target = CommandTarget::Active;
        c().focusPane(p);
        m_window->buttonBar()->trigger(command);
        QVERIFY(!c().canSendTo(p));
        QVERIFY(!c().terminal(p)->sendQueue()->send({QStringLiteral("x"), QByteArray("queued\r")}));
        CommandWindow* lines = m_window->commandWindow();
        lines->confirmSeveral = [](int) { return true; };
        lines->editor()->setPlainText(QStringLiteral("from the command window"));
        for (const auto to : {CommandWindow::To::Active, CommandWindow::To::Visible, CommandWindow::To::All}) {
            lines->setTo(to);
            const auto targets = lines->targets();
            QVERIFY(std::find(targets.begin(), targets.end(), p) == targets.end());
            if (to == CommandWindow::To::Active) lines->send();
            lines->setImmediate(true);
            c().routeKeysTo(p, {p}, "k");
            lines->setImmediate(false);
        }
        // Phase 16 part 5: files.
        const QString path = m_dir.filePath(QStringLiteral("to-send.txt"));
        {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly) && f.write("from a file\n") > 0);
        }
        FileSendOptions how;
        QVERIFY(!c().sendFile(p, path, how));
        how.binary = true;
        QVERIFY(!c().sendFile(p, path, how));
        QVERIFY(!c().startCapture(p, m_dir.filePath(QStringLiteral("captured.txt")), true));
        QVERIFY(!m_window->action(ActionId::SendTextFile)->isEnabled() || ws().activePane() != p);
        QVERIFY(!c().startRecording(p));
        for (const auto& [live, title] : c().livePanes()) QVERIFY(live != p);
        const std::size_t windows = ws().windows().size();
        const TabId tab = ws().pane(p)->tab;
        c().closePane(p);
        c().closeTab(tab);
        c().closeOtherTabs(ws().pane(other)->tab);
        QVERIFY(!c().reconnect(p));
        c().disconnectPane(p);
        QVERIFY(!c().clone(p, WorkspaceController::CloneTo::NewTab));
        QVERIFY(!c().clone(p, WorkspaceController::CloneTo::NewWindow));
        QVERIFY(!c().moveTabToNewWindow(tab));
        QVERIFY(!c().movePaneToNewWindow(p));
        QVERIFY(!c().movePaneToNewTab(p));
        QVERIFY(ws().pane(p) != nullptr);
        QCOMPARE(ws().pane(p)->status, PaneStatus::Running);
        QCOMPARE(ws().windows().size(), windows);
        QSignalSpy log(&c(), &WorkspaceController::loggingRequested);
        emit v->startLoggingRequested();
        QCOMPARE(log.count(), 0);
        QTest::qWait(200);
    }

private slots:
    void initTestCase() { QAccessible::setActive(true); }
    void init() {
        const QString n = QString::number(++m_counter);
        m_settings = std::make_unique<st::app::Settings>(m_dir.filePath(n + QStringLiteral(".ini")));
        auto opened = SessionManager::open(std::filesystem::path(m_dir.filePath(n + QStringLiteral(".db")).toStdWString()),
                                           std::make_shared<st::security::InMemoryCredentialStore>());
        QVERIFY(opened.ok());
        m_manager = std::move(opened).value();
        m_window = std::make_unique<MainWindow>(*m_settings);
        m_window->setDataDirectory(m_dir.path());
        m_window->setSessionManager(m_manager.get());
        m_window->resize(1100, 700);
        m_window->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
        c().locks().setHashForTesting(quickHash);
        m_now = 1000;
        c().locks().setClockForTesting([this] { return m_now; });
    }
    void cleanup() {
        m_window.reset();
        m_manager.reset();
        m_settings.reset();
    }

    // ------------------------------------------------------------------------------------------- the password

    void onlyTheRightPasswordMatches() {
        const std::vector<std::uint8_t> salt(16, 3);
        const auto made = PasswordLock::create(SecureString("a-password"), salt, quickHash);
        QVERIFY(made != nullptr);
        QVERIFY(made->matches(SecureString("a-password")));
        for (const char* wrong : {"", "a", "a-passwore", "a-password ", "A-password"}) QVERIFY2(!made->matches(SecureString(wrong)), wrong);
        QVERIFY(PasswordLock::create(SecureString(""), salt, quickHash) == nullptr);
        QVERIFY(PasswordLock::create(SecureString("x"), {}, quickHash) == nullptr);
        const auto broken = [](std::string_view, const std::vector<std::uint8_t>&) { return std::vector<std::uint8_t>(); };
        QVERIFY(PasswordLock::create(SecureString("x"), salt, broken) == nullptr);
    }

    // PBKDF2-HMAC-SHA-512: the widely published vector for "password", "salt", one round.
    void theHashIsTheStandardOne() {
        const std::string salt = "salt";
        const auto hash = st::platform::win::pbkdf2Sha512("password", {salt.begin(), salt.end()}, 1);
        QCOMPARE(QByteArray(reinterpret_cast<const char*>(hash.data()), static_cast<qsizetype>(hash.size())).toHex(),
                 QByteArray("867f70cf1ade02cff3752599a3a53dc4af34c7a669815ae5d513554e1c8cf252c02d470a285a0501bad999bfe943c08f050235d7d68b1da55e63f73b60a57fce"));
        const auto a = st::platform::win::randomBytes(16), b = st::platform::win::randomBytes(16);
        QCOMPARE(a.size(), size_t(16));
        QVERIFY(a != b);
    }

    void attemptsHaveToWaitLongerAndLonger() {
        std::int64_t now = 0;
        AttemptLimiter l([&] { return now; });
        l.wrong();
        l.wrong();
        QCOMPARE(l.waitMs(), std::int64_t(0));
        for (const std::int64_t expected : {5000, 10000, 20000, 40000, 60000, 60000}) {
            l.wrong();
            QCOMPARE(l.waitMs(), expected);
            now += expected - 1;
            QCOMPARE(l.waitMs(), std::int64_t(1));
            now += 1;
            QCOMPARE(l.waitMs(), std::int64_t(0));
        }
        for (int i = 0; i < 1000; ++i) l.wrong();
        QCOMPARE(l.waitMs(), std::int64_t(60000));
        l.right();
        QCOMPARE(l.waitMs(), std::int64_t(0));
    }

    // L1: real work for every guess, and the window never waits for it.
    void theRealHashTakesItsTimeOnAnotherThread() {
        const PaneId p = c().openLoopback().value();
        LockService fresh(c());
        qint64 longest = 0;
        QElapsedTimer beat;
        QTimer ticks;
        ticks.setInterval(5);
        connect(&ticks, &QTimer::timeout, this, [&] { longest = std::max(longest, beat.restart()); });
        beat.start();
        ticks.start();
        bool locked = false;
        fresh.lockPanes({p}, SecureString(kPassword), true, [&](const QString& problem) { locked = problem.isEmpty(); });
        QVERIFY(!c().isLocked(p));  // returned at once
        QTRY_VERIFY(locked);
        QElapsedTimer t;
        t.start();
        bool answered = false;
        QString answer;
        fresh.unlock(LockScope::Pane, p, SecureString("wrong"), [&](const QString& problem) {
            answer = problem;
            answered = true;
        });
        while (!answered) QTest::qWait(1);
        const qint64 check = t.elapsed();
        ticks.stop();
        QVERIFY(!answer.isEmpty());
        qInfo("one password check: %lld ms; longest gap of the event loop %lld ms", check, longest);
#ifdef NDEBUG
        QVERIFY2(check >= 100, qPrintable(QString::number(check)));
        QVERIFY2(longest <= 50, qPrintable(QString::number(longest)));
#endif
        bool open = false;
        fresh.unlock(LockScope::Pane, p, SecureString(kPassword), [&](const QString& problem) { open = problem.isEmpty(); });
        QTRY_VERIFY(open);
        QVERIFY(!c().isLocked(p));
    }

    // -------------------------------------------------------------------------------------- what is refused

    void aLockedPaneReceivesNothing_data() {
        QTest::addColumn<bool>("hide");
        QTest::addColumn<int>("scope");
        for (const bool hide : {true, false}) {
            QTest::addRow("pane, %s", hide ? "hidden" : "readable") << hide << static_cast<int>(LockScope::Pane);
            QTest::addRow("window, %s", hide ? "hidden" : "readable") << hide << static_cast<int>(LockScope::Window);
            QTest::addRow("all, %s", hide ? "hidden" : "readable") << hide << static_cast<int>(LockScope::All);
        }
    }
    void aLockedPaneReceivesNothing() {
        QFETCH(bool, hide);
        QFETCH(int, scope);
        const auto which = static_cast<LockScope>(scope);
        RecordingPeer peer, neighbour;
        const PaneId other = open(neighbour.port(), "other");
        const PaneId p = open(peer.port(), "target");
        QVERIFY(p != kNoId && other != kNoId);
        c().routeKeyboardInput(p, "before");
        QTRY_VERIFY(peer.received().contains("before"));
        QVERIFY(lock(which, p, hide));
        QCOMPARE(c().lockScope(p), which);
        QCOMPARE(c().lockScope(other), which == LockScope::Pane ? LockScope::None : which);
        QTest::qWait(100);
        const QByteArray before = peer.received();
        tryEverything(p, other);
        QCOMPARE(peer.received(), before);
        if (which == LockScope::Pane) QVERIFY(neighbour.received().contains('b'));  // broadcast still reaches the open one
        // The connection is alive, and the right password brings everything back.
        QCOMPARE(unlock(which, which == LockScope::Window ? m_window->windowId() : p, kPassword), QString());
        QVERIFY(!c().isLocked(p) && !c().hasLocks());
        c().routeKeyboardInput(p, "after");
        QTRY_VERIFY(peer.received().contains("after"));
        QVERIFY(view(p)->visibleText().contains(QLatin1String(kSecretText)));
        QVERIFY(m_window->action(ActionId::NewTab)->isEnabled() && m_window->menuBar()->isEnabled());
    }

    void outputGoesOnWhileLocked() {
        RecordingPeer peer;
        const PaneId p = open(peer.port(), "target");
        QVERIFY(p != kNoId);
        const QString log = m_dir.filePath(QStringLiteral("locked-%1.log").arg(m_counter));
        QVERIFY(c().terminal(p)->session()->startRecording(log));
        c().routeKeyboardInput(p, "more\r");
        QVERIFY(lock(LockScope::Pane, p, true));
        QTest::qWait(900);  // the answer arrives while it is locked
        QVERIFY(view(p)->visibleText().isEmpty());
        QCOMPARE(unlock(LockScope::Pane, p, kPassword), QString());
        QVERIFY2(view(p)->visibleText().contains(QStringLiteral("ANSWER-WHILE-LOCKED")), qPrintable(view(p)->visibleText()));
        c().terminal(p)->session()->stopRecording();
        QTRY_VERIFY([&] {
            QFile f(log);
            return f.open(QIODevice::ReadOnly) && f.readAll().contains("ANSWER-WHILE-LOCKED");
        }());
    }

    // ---------------------------------------------------------------------------------------- what is hidden

    void hiddenOutputIsNowhere() {
        RecordingPeer peer;
        const PaneId p = open(peer.port(), "target");
        QVERIFY(p != kNoId);
        c().terminal(p)->session()->feedNow("\x1b]0;TITLE-SECRET\x07");
        QTRY_VERIFY(c().tabTitle(ws().pane(p)->tab).contains(QStringLiteral("TITLE-SECRET")));
        const QImage readable = view(p)->viewport()->grab().toImage();
        QVERIFY(lock(LockScope::Pane, p, true));
        QGuiApplication::clipboard()->setText(QStringLiteral("untouched"));
        view(p)->selectAll();
        view(p)->copySelection();
        QCOMPARE(QGuiApplication::clipboard()->text(), QStringLiteral("untouched"));
        QVERIFY(view(p)->visibleText().isEmpty());
        view(p)->openSearch();
        QVERIFY(!view(p)->isSearchOpen());
        // A picture of the view itself is one colour; the terminal is not even shown in the window.
        const QImage hidden = view(p)->viewport()->grab().toImage();
        QVERIFY(hidden != readable);
        for (int y = 0; y < hidden.height(); y += 3) {
            for (int x = 0; x < hidden.width(); x += 3) QCOMPARE(hidden.pixel(x, y), hidden.pixel(0, 0));
        }
        QVERIFY(!view(p)->isVisible());
        QVERIFY(frame(p)->lockPanel() != nullptr && frame(p)->lockPanel()->isVisible());
        // No accessible object of the window says it.
        QStringList said;
        std::function<void(QAccessibleInterface*, int)> walk = [&](QAccessibleInterface* i, int depth) {
            if (i == nullptr || !i->isValid() || depth > 25) return;
            for (const auto role : {QAccessible::Name, QAccessible::Description, QAccessible::Value}) said << i->text(role);
            if (auto* text = i->textInterface()) said << text->text(0, text->characterCount());
            for (int n = 0; n < i->childCount(); ++n) walk(i->child(n), depth + 1);
        };
        walk(QAccessible::queryAccessibleInterface(m_window.get()), 0);
        walk(QAccessible::queryAccessibleInterface(view(p)), 0);
        QVERIFY(said.size() > 20);
        said << m_window->windowTitle() << c().tabTitle(ws().pane(p)->tab) << c().paneName(p);
        const QString all = said.join(QLatin1Char('\n'));
        QVERIFY(!all.contains(QLatin1String(kSecretText)));
        QVERIFY2(!all.contains(QStringLiteral("TITLE-SECRET")), qPrintable(m_window->windowTitle()));
        QVERIFY(all.contains(QStringLiteral("target")));
        QCOMPARE(unlock(LockScope::Pane, p, kPassword), QString());
        QVERIFY(view(p)->isVisible());
        QVERIFY(c().tabTitle(ws().pane(p)->tab).contains(QStringLiteral("TITLE-SECRET")));
    }

    void readableOutputCanBeReadAndCopied() {
        RecordingPeer peer;
        const PaneId p = open(peer.port(), "target");
        QVERIFY(p != kNoId);
        QVERIFY(lock(LockScope::Pane, p, false));
        QVERIFY(view(p)->isVisible());
        QVERIFY(view(p)->visibleText().contains(QLatin1String(kSecretText)));
        view(p)->selectAll();
        view(p)->copySelection();
        QVERIFY(QGuiApplication::clipboard()->text().contains(QLatin1String(kSecretText)));
        QVERIFY(frame(p)->lockPanel()->isVisible());
        QCOMPARE(unlock(LockScope::Pane, p, kPassword), QString());
    }

    void aHiddenPaneKeepsItsSize() {
        RecordingPeer peer;
        const PaneId p = open(peer.port(), "target");
        QVERIFY(p != kNoId);
        const int columns = view(p)->columns(), rows = view(p)->rows();
        // Also no size in between: each one would go to the server.
        struct Sizes : QObject {
            TerminalView* view = nullptr;
            QStringList seen;
            bool eventFilter(QObject*, QEvent* event) override {
                if (event->type() == QEvent::Resize) {
                    QTimer::singleShot(0, this, [this, now = static_cast<QResizeEvent*>(event)->size()] { seen << QStringLiteral("%1x%2").arg(now.width()).arg(now.height()); });
                }
                return false;
            }
        } sizes;
        sizes.view = view(p);
        const QSize before = view(p)->size();
        view(p)->installEventFilter(&sizes);
        for (const LockScope scope : {LockScope::Pane, LockScope::Window}) {
            QVERIFY(lock(scope, p, true));
            QTest::qWait(100);
            QCOMPARE(view(p)->columns(), columns);
            QCOMPARE(view(p)->rows(), rows);
            QCOMPARE(unlock(scope, scope == LockScope::Pane ? p : m_window->windowId(), kPassword), QString());
            QTest::qWait(100);
            QCOMPARE(view(p)->columns(), columns);
            QCOMPARE(view(p)->rows(), rows);
        }
        sizes.seen.removeAll(QStringLiteral("%1x%2").arg(before.width()).arg(before.height()));
        QVERIFY2(sizes.seen.isEmpty(), qPrintable(sizes.seen.join(QStringLiteral(", "))));
    }

    // ---------------------------------------------------------------------------------------- windows and scopes

    void aLockedWindowCoversEverythingAndComesBack() {
        RecordingPeer peer;
        const PaneId p = open(peer.port(), "target");
        QVERIFY(p != kNoId);
        m_window->action(ActionId::ToggleActiveSessions)->trigger();
        QTRY_VERIFY(m_window->activeSessionsDock()->isVisible());
        const QByteArray state = m_window->saveState();
        QVERIFY(lock(LockScope::Window, p, true));
        LockPanel* panel = m_window->lockPanel();
        QVERIFY(panel != nullptr && panel->isVisible());
        QCOMPARE(panel->geometry(), m_window->rect());
        QVERIFY(!m_window->menuBar()->isEnabled());
        QVERIFY(!m_window->activeSessions()->isVisible());  // covered is not enough: it would still answer UI Automation
        QVERIFY(!m_window->sessionBrowser()->isVisible());
        QVERIFY(!view(p)->isVisible());
        QCOMPARE(m_window->childAt(m_window->rect().center())->window(), static_cast<QWidget*>(m_window.get()));
        for (const QPoint& at : {QPoint(5, 5), m_window->rect().center(), QPoint(m_window->width() - 5, m_window->height() - 5)}) {
            QWidget* on = m_window->childAt(at);
            QVERIFY(on == panel || panel->isAncestorOf(on));  // the panel is on top everywhere
        }
        for (const ActionId id : {ActionId::NewTab, ActionId::QuickConnect, ActionId::CommandPalette, ActionId::CloseWindow}) QVERIFY(!m_window->action(id)->isEnabled());
        // Nothing can be opened in it, also not by a part of the program that does not use the menus.
        QVERIFY(!c().openLoopback());
        // Closing it, and ending the program, is refused.
        m_window->close();
        QVERIFY(m_window->isVisible());
        QVERIFY(!m_window->app().quit());
        const auto boxes = m_window->findChildren<QMessageBox*>(QStringLiteral("lockedQuit"));
        QVERIFY(!boxes.isEmpty());
        for (auto* b : boxes) b->close();
        // Through the panel, as a user does.
        panel->password()->setText(QString::fromLatin1(kPassword));
        QTest::keyClick(panel->password(), Qt::Key_Return);
        QTRY_VERIFY(!c().hasLocks());
        QTRY_VERIFY(m_window->menuBar()->isEnabled() && m_window->activeSessions()->isVisible() && m_window->sessionBrowser()->isVisible() && view(p)->isVisible());
        QVERIFY(m_window->lockPanel() == nullptr);
        QCOMPARE(m_window->saveState(), state);
        QVERIFY(m_window->action(ActionId::CommandPalette)->isEnabled());
        QCOMPARE(ws().activePane(), p);
    }

    // Phase 15, seen in the gallery at 200 %: the password field shares its row with the other bars.
    void thePasswordFieldIsUsableInANarrowWindow() {
        const PaneId p = c().openLoopback().value();
        const QSize before = m_window->size();
        for (const int width : {1280, 900, 700, 500}) {
            m_window->resize(width, before.height());
            QVERIFY(lock(LockScope::Window, p, false));
            LockPanel* panel = m_window->lockPanel();
            QVERIFY(panel != nullptr);
            QTRY_VERIFY2(panel->password()->isVisible() && panel->unlockButton()->isVisible(), qPrintable(QString::number(width)));
            QVERIFY2(panel->password()->visibleRegion().boundingRect() == panel->password()->rect(), qPrintable(QString::number(width)));
            QVERIFY2(panel->unlockButton()->visibleRegion().boundingRect() == panel->unlockButton()->rect(), qPrintable(QString::number(width)));
            const QFontMetrics fm(panel->password()->font());
            QVERIFY2(panel->password()->width() > fm.horizontalAdvance(panel->password()->placeholderText()) + 8, qPrintable(QString::number(width)));
            QCOMPARE(unlock(LockScope::Window, m_window->windowId(), kPassword), QString());
        }
        m_window->resize(before);
    }

    // A lock says nothing about the connection: no green "connected" over a session that failed.
    void aLockDoesNotClaimAConnection() {
        std::uint16_t closed = 0;
        {
            RecordingPeer gone;
            closed = gone.port();
        }
        SavedSession s;
        s.name = "nobody there";
        s.protocol = Protocol::RawTcp;
        s.raw.host = "127.0.0.1";
        s.raw.port = closed;
        m_window->openSavedSession(QString::fromStdString(m_manager->createSession(s).value().id));
        const PaneId p = ws().activePane();
        QTRY_COMPARE_WITH_TIMEOUT(c().terminal(p)->status(), PaneStatus::Failed, 15000);
        QVERIFY(lock(LockScope::Pane, p, true));
        LockPanel* panel = m_window->findChild<LockPanel*>(QStringLiteral("lockPanel"));
        QVERIFY(panel != nullptr && panel->isVisible());
        for (const QLabel* l : panel->findChildren<QLabel*>()) QVERIFY2(!l->text().contains(QStringLiteral("open")), qPrintable(l->text()));
        const QImage image = panel->grab().toImage();
        int green = 0;
        for (int y = 0; y < image.height(); ++y) {
            for (int x = 0; x < image.width(); ++x) {
                const QColor at = image.pixelColor(x, y);
                if (at.hsvSaturation() > 100 && at.hsvHue() > 80 && at.hsvHue() < 170) ++green;
            }
        }
        QCOMPARE(green, 0);
        QCOMPARE(unlock(LockScope::Pane, p, kPassword), QString());
    }

    void locksOfDifferentScopesAddUp() {
        const PaneId a = c().openLoopback().value();
        const PaneId b = c().openLoopback().value();
        MainWindow* second = m_window->app().newWindow();
        (void)c().openLoopback();
        QVERIFY(lock(LockScope::Pane, a, true));
        QVERIFY(lock(LockScope::All, a, true, "another"));
        QVERIFY(m_window->lockPanel() != nullptr && second->lockPanel() != nullptr);
        QVERIFY(!c().openWindow());
        QCOMPARE(unlock(LockScope::All, 0, kPassword), QStringLiteral("Wrong password."));  // the pane's, not this one's
        QCOMPARE(unlock(LockScope::All, 0, "another"), QString());
        QVERIFY(second->lockPanel() == nullptr);
        QCOMPARE(c().lockScope(a), LockScope::Pane);  // still has its own
        QCOMPARE(c().lockScope(b), LockScope::None);
        // Close Other Tabs leaves the locked one, and so does closing its window.
        c().closeOtherTabs(ws().pane(b)->tab);
        QVERIFY(ws().pane(a) != nullptr);
        c().closeWindow(m_window->windowId());
        QVERIFY(ws().pane(a) != nullptr && m_window->isVisible());
        QCOMPARE(unlock(LockScope::Pane, a, kPassword), QString());
    }

    void wrongPasswordsWaitAlsoForOtherPanes() {
        const PaneId a = c().openLoopback().value(), b = c().openLoopback().value();
        QVERIFY(lock(LockScope::Pane, a, true));
        QVERIFY(lock(LockScope::Pane, b, true));
        for (int i = 0; i < 3; ++i) QCOMPARE(unlock(LockScope::Pane, a, "guess"), QStringLiteral("Wrong password."));
        QVERIFY(unlock(LockScope::Pane, b, kPassword).contains(QStringLiteral("Wait 5 second")));  // the right one, but too soon
        QVERIFY(c().isLocked(b));
        m_now += 5000;
        QCOMPARE(unlock(LockScope::Pane, b, kPassword), QString());
        QCOMPARE(unlock(LockScope::Pane, a, kPassword), QString());
    }

    void attemptsCannotRunSideBySide() {
        const PaneId a = c().openLoopback().value();
        QVERIFY(lock(LockScope::Pane, a, true));
        QStringList answers;
        for (int i = 0; i < 5; ++i) c().locks().unlock(LockScope::Pane, a, SecureString("guess"), [&](const QString& problem) { answers << problem; });
        QTRY_COMPARE(answers.size(), 5);
        QCOMPARE(answers.count(QStringLiteral("Wrong password.")), 1);
        QVERIFY(c().isLocked(a));
        QCOMPARE(unlock(LockScope::Pane, a, kPassword), QString());
    }

    void aRecordingEndsWithTheLock() {
        RecordingPeer peer;
        const PaneId p = open(peer.port(), "target");
        QVERIFY(c().startRecording(p));
        QVERIFY(lock(LockScope::Pane, p, true));
        QVERIFY(!c().isRecording());
        QCOMPARE(unlock(LockScope::Pane, p, kPassword), QString());
    }

    // Phase 16: what was recorded until then is not lost with it. The review opens when nothing covers the session any more.
    void aRecordingIsReviewedAfterTheLock() {
        RecordingPeer peer;
        const PaneId p = open(peer.port(), "target");
        QVERIFY(c().startRecording(p));
        c().routeKeyboardInput(p, "uname -a\r");
        int reviews = 0;
        std::vector<MacroStep> steps;
        QString note;
        connect(m_window.get(), &MainWindow::macroReviewShown, this, [&](MacroEditorDialog* dialog) {
            ++reviews;
            QVERIFY(!c().isLocked(p));
            steps = dialog->edited().steps;
            note = dialog->noteLabel()->text();
            QTimer::singleShot(0, dialog, &QDialog::reject);
        });
        QVERIFY(lock(LockScope::Pane, p, true));
        QVERIFY(lock(LockScope::Window, p, true, "another"));
        QVERIFY(!c().isRecording());
        QCOMPARE(unlock(LockScope::Window, m_window->windowId(), "another"), QString());
        QTest::qWait(100);
        QCOMPARE(reviews, 0);  // its own lock is still there
        QCOMPARE(unlock(LockScope::Pane, p, kPassword), QString());
        QTRY_COMPARE(reviews, 1);
        QCOMPARE(steps.size(), std::size_t(1));
        QCOMPARE(QString::fromStdString(steps[0].text), QStringLiteral("uname -a"));
        QVERIFY2(note.contains(QStringLiteral("locked")), qPrintable(note));
        QTest::qWait(100);
        QCOMPARE(reviews, 1);  // offered once
        QVERIFY(m_manager->listMacros().value().empty());
    }

    void theDialogNeedsTheSamePasswordTwice() {
        const PaneId p = c().openLoopback().value();
        LockDialog d(c(), LockScope::Pane, {p}, m_window->windowId());
        QCOMPARE(d.password()->echoMode(), QLineEdit::Password);
        QVERIFY(d.hideOutput()->isChecked());
        QVERIFY(!d.lockButton()->isEnabled());
        d.password()->setText(QStringLiteral("abc"));
        d.repeat()->setText(QStringLiteral("abd"));
        QVERIFY(!d.lockButton()->isEnabled());
        d.repeat()->setText(QStringLiteral("abc"));
        QVERIFY(d.lockButton()->isEnabled());
        QVERIFY(d.hint()->text().contains(QStringLiteral("short")));
        d.accept();
        QVERIFY(d.password()->text().isEmpty() && d.repeat()->text().isEmpty());
        QTRY_COMPARE(d.result(), static_cast<int>(QDialog::Accepted));
        QVERIFY(c().isLocked(p));
        QCOMPARE(unlock(LockScope::Pane, p, "abc"), QString());
    }

    void thePasswordIsInNoFile() {
        const PaneId p = c().openLoopback().value();
        QVERIFY(lock(LockScope::Pane, p, true));
        c().saveWorkspace();
        QCOMPARE(unlock(LockScope::Pane, p, "wrong-guess-99"), QStringLiteral("Wrong password."));
        QCOMPARE(unlock(LockScope::Pane, p, kPassword), QString());
        int files = 0;
        for (const QFileInfo& f : QDir(m_dir.path()).entryInfoList(QDir::Files)) {
            QFile in(f.filePath());
            if (!in.open(QIODevice::ReadOnly)) continue;
            ++files;
            const QByteArray all = in.readAll();
            QVERIFY2(!all.contains(kPassword) && !all.contains("wrong-guess-99"), qPrintable(f.fileName()));
        }
        QVERIFY(files > 0);
    }

    // L2: 3 windows with 40 panes, without the hash.
    void lockingEverythingIsFast() {
        const auto fill = [&](int n) {
            for (int i = 0; i < n; ++i) (void)c().openLoopback(i % 4 == 0 ? Placement::NewTab : Placement::NewPane);
        };
        fill(28);
        (void)m_window->app().newWindow();
        fill(6);
        (void)m_window->app().newWindow();
        fill(6);
        QCOMPARE(ws().paneCount(), size_t(40));
        QTest::qWait(200);
        double closed = 0, opened = 0;
        QElapsedTimer t;
        const auto connection = connect(&c(), &WorkspaceController::locksChanged, this, [&] { (c().hasLocks() ? closed : opened) = static_cast<double>(t.nsecsElapsed()) / 1e6; });
        t.start();
        QVERIFY(lock(LockScope::All, kNoId, true));
        t.restart();
        QCOMPARE(unlock(LockScope::All, 0, kPassword), QString());
        disconnect(connection);
        qInfo("3 windows, 40 panes: locked in %.1f ms, unlocked in %.1f ms", closed, opened);
#ifdef NDEBUG
        QVERIFY2(closed <= 100.0 && opened <= 100.0, qPrintable(QStringLiteral("%1 / %2").arg(closed).arg(opened)));
#endif
    }
};

QTEST_MAIN(LockTest)
#include "test_lock.moc"
