// Phase 16 part 1.1: questions during a lock (docs/security/locking.md, "Questions"). Automatic reconnects and logon actions
// go on while something is locked. Whoever does not know the password must not be able to answer what they ask: a new or
// changed host key, a password, a code, "send the password in clear text". Every question that can open without a user action is
// provoked here under every scope, from a lock that was there before it and from one that starts while it is open.
#include <QApplication>
#include <QDialog>
#include <QFileDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSystemTrayIcon>
#include <QtTest>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <mutex>

#include "app/Settings.h"
#include "conn_fixture.h"
#include "security/HostKeyStore.h"
#include "security/InMemoryCredentialStore.h"
#include "security/PasswordLock.h"
#include "sessions/SessionManager.h"
#include "sftp/SftpConnection.h"
#include "ssh_fixture.h"
#include "terminal/TerminalSession.h"
#include "ui/ActiveTerminal.h"
#include "ui/ForwardingController.h"
#include "ui/ForwardingView.h"
#include "ui/LockService.h"
#include "ui/LockWidgets.h"
#include "ui/LogonRunner.h"
#include "ui/MainWindow.h"
#include "ui/ReconnectScheduler.h"
#include "ui/RemoteEditor.h"
#include "ui/SftpBrowser.h"
#include "ui/SftpController.h"
#include "ui/TerminalTransfer.h"
#include "ui/TrayController.h"
#include "ui/WindowManager.h"
#include "ui/WorkspaceController.h"
#include "ui/WorkspaceView.h"
#include "ui/terminal/TerminalView.h"
#include "xfer/Crc.h"
#include "xfer/Engine.h"
#include "xfer/Zmodem.h"

using namespace st::ui;
using namespace st::workspace;
using namespace st::sessions;
using st::security::SecureString;

namespace {

constexpr const char* kLockPassword = "correct horse";
constexpr const char* kLogin = "login-secret-11";

std::vector<std::uint8_t> quickHash(std::string_view password, const std::vector<std::uint8_t>& salt) {
    std::vector<std::uint8_t> out(64, 7);
    for (std::size_t i = 0; i < password.size(); ++i) {
        out[i % 64] = static_cast<std::uint8_t>(out[i % 64] * 31 + static_cast<unsigned char>(password[i]) + salt[i % salt.size()]);
    }
    return out;
}

QString textOf(const QDialog* d) {
    if (const auto* box = qobject_cast<const QMessageBox*>(d)) return box->windowTitle() + QStringLiteral(": ") + box->text();
    QString out = d->windowTitle();
    for (const QLabel* l : d->findChildren<QLabel*>()) out += QStringLiteral(" | ") + l->text();
    return out;
}

/// Looks at the dialogs every 20 ms, also from inside a nested event loop (exec()). While `forbidden()` holds, every open
/// dialog is noted as a fault and, after `patienceMs`, closed so that the test can go on. Otherwise `answer` gets it once.
class Watch : public QObject {
public:
    std::function<bool()> forbidden;
    std::function<void(QDialog*)> answer;
    QStringList faults;
    QStringList seen;
    int patienceMs = 600;

    Watch() {
        m_timer.setInterval(20);
        connect(&m_timer, &QTimer::timeout, this, &Watch::look);
        m_timer.start();
    }
    static QList<QDialog*> open() {
        QList<QDialog*> out;
        for (QWidget* w : QApplication::topLevelWidgets()) {
            auto* d = qobject_cast<QDialog*>(w);
            if (d != nullptr && d->isVisible() && d->objectName() != QLatin1String("lockedQuit")) out << d;
        }
        return out;
    }

private:
    void look() {
        if (m_busy) return;
        m_busy = true;
        if (const auto all = open(); !all.isEmpty()) {  // the innermost first; the others get their turn when it is gone
            QDialog* d = all.first();
            if (forbidden && forbidden()) {
                if (m_fault != d) {
                    m_fault = d;
                    m_since.start();
                } else if (m_since.elapsed() >= patienceMs) {
                    faults << textOf(d);
                    d->done(0);
                }
            } else if (!m_answered.contains(d)) {
                m_answered << d;
                connect(d, &QObject::destroyed, this, [this, d] { m_answered.removeAll(d); });
                seen << textOf(d);
                if (answer) answer(d);
            }
        }
        m_busy = false;
    }
    QTimer m_timer;
    QList<QDialog*> m_answered;
    QPointer<QDialog> m_fault;
    QElapsedTimer m_since;
    bool m_busy = false;
};

void press(QDialog* d, const QString& button) {
    for (auto* b : d->findChildren<QAbstractButton*>()) {
        if (b->text().remove(QLatin1Char('&')) == button) {
            b->click();
            return;
        }
    }
    qWarning() << "no button" << button << "in" << textOf(d);
    d->done(0);
}

/// Asks for a password like a device, keeps what it gets.
class PromptingPeer {
public:
    PromptingPeer()
        : m_peer([this](int index, conntest::net::SocketHandle s, conntest::ParallelPeer&) {
              m_connections = index + 1;
              QThread::msleep(static_cast<unsigned long>(m_delayMs.load()));
              conntest::MultiPeer::sendAll(s, "login ready\r\nPassword:");
              char buffer[512];
              while (!m_stop) {
                  if (m_hangUp.exchange(false)) return;
                  auto io = st::ssh::net::IoStatus::Ok;
                  const long n = st::ssh::net::recvSome(s, buffer, sizeof buffer, io);
                  if (io == st::ssh::net::IoStatus::Closed || io == st::ssh::net::IoStatus::Error) return;
                  if (n <= 0) {
                      QThread::msleep(2);
                      continue;
                  }
                  std::lock_guard l(m_mutex);
                  m_received.append(buffer, n);
              }
          }) {}
    ~PromptingPeer() { m_stop = true; }
    [[nodiscard]] int port() const { return m_peer.port(); }
    void setDelay(int ms) { m_delayMs = ms; }
    void hangUp() { m_hangUp = true; }
    [[nodiscard]] int connections() const { return m_connections; }
    QByteArray received() {
        std::lock_guard l(m_mutex);
        return m_received;
    }

private:
    std::atomic<bool> m_stop{false};
    std::atomic<bool> m_hangUp{false};
    std::atomic<int> m_delayMs{0};
    std::atomic<int> m_connections{0};
    std::mutex m_mutex;
    QByteArray m_received;
    conntest::ParallelPeer m_peer;
};

/// The files a remote sz sends.
struct RemoteFiles final : st::xfer::SenderSource {
    std::vector<std::pair<std::string, std::string>> files;
    std::size_t next = 0, pos = 0;
    std::optional<st::xfer::FileInfo> nextFile() override {
        if (next >= files.size()) return std::nullopt;
        st::xfer::FileInfo info;
        info.name = files[next].first;
        info.size = files[next].second.size();
        pos = 0;
        ++next;
        return info;
    }
    std::size_t read(char* buffer, std::size_t capacity, bool& error) override {
        error = false;
        const std::string& d = files[next - 1].second;
        const std::size_t n = std::min(capacity, d.size() - pos);
        std::memcpy(buffer, d.data() + pos, n);
        pos += n;
        return n;
    }
    bool seek(std::uint64_t offset) override {
        pos = static_cast<std::size_t>(offset);
        return offset <= files[next - 1].second.size();
    }
    std::uint32_t crc32(std::uint64_t length) override { return st::xfer::crc32(std::string_view(files[next - 1].second).substr(0, length)); }
    void fileDone(bool) override {}
};

/// A remote `sz` that waits for go() before it starts.
class SendingPeer {
public:
    SendingPeer()
        : m_peer([this](conntest::net::SocketHandle s, conntest::TcpPeer& peer) {
              peer.sendAll(s, "ready$ ");
              while (!m_go && !peer.stopping()) QThread::msleep(2);
              RemoteFiles files;
              files.files = {{"report.txt", std::string(5000, 'r')}};
              const auto engine = st::xfer::makeZmodemSender(files, {});
              engine->start(st::xfer::Clock::now());
              std::vector<char> buffer(16 * 1024);
              while (!peer.stopping()) {
                  st::xfer::produce(*engine, 64 * 1024, st::xfer::Clock::now());
                  const std::string out = engine->takeOutput();
                  if (!out.empty() && !peer.sendAll(s, QByteArray(out.data(), static_cast<qsizetype>(out.size())))) break;
                  auto io = st::ssh::net::IoStatus::Ok;
                  const long n = st::ssh::net::recvSome(s, buffer.data(), buffer.size(), io);
                  if (io == st::ssh::net::IoStatus::Closed || io == st::ssh::net::IoStatus::Error) break;
                  if (n > 0) {
                      {
                          std::lock_guard l(m_mutex);
                          m_received.append(buffer.data(), n);
                      }
                      engine->receive(std::string_view(buffer.data(), static_cast<std::size_t>(n)), st::xfer::Clock::now());
                  } else {
                      QThread::msleep(1);
                  }
                  if (!engine->finished()) engine->tick(st::xfer::Clock::now());
              }
          }) {}
    [[nodiscard]] int port() const { return m_peer.port(); }
    void go() { m_go = true; }
    QByteArray received() {
        std::lock_guard l(m_mutex);
        return m_received;
    }

private:
    std::atomic<bool> m_go{false};
    std::mutex m_mutex;
    QByteArray m_received;
    conntest::TcpPeer m_peer;
};

enum Question { NewHostKey, ChangedHostKey, Password, Passphrase, Code };

}  // namespace

class LockQuestionsTest : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    sshtest::PyServer m_passwordServer, m_codeServer, m_keyServer;
    std::unique_ptr<st::app::Settings> m_settings;
    std::unique_ptr<SessionManager> m_manager;
    std::unique_ptr<MainWindow> m_window;
    QString m_data;
    int m_counter = 0;

    WorkspaceController& c() { return m_window->controller(); }
    const Workspace& ws() { return c().workspace(); }
    PaneStatus status(PaneId p) { return c().terminal(p)->status(); }
    QString knownHosts() const { return m_data + QStringLiteral("/known_hosts"); }
    QByteArray knownHostsBytes() const {
        QFile f(knownHosts());
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    }
    void trust(const QString& hostKey, quint16 port) {
        const auto key = sshtest::readPublicKey(hostKey + QStringLiteral(".pub"));
        QVERIFY(key);
        st::security::KnownHostsFile store(knownHosts().toStdString());
        QVERIFY(store.add({"127.0.0.1", port, key->type.toStdString(), key->base64.toStdString()}));
    }
    QString screen(PaneId p) {
        const auto& term = c().terminal(p)->session()->terminal();
        std::string out;
        std::vector<st::term::Cell> scratch;
        for (std::int64_t id = term.firstLine(); id < term.screenTopLine() + term.rows(); ++id) {
            bool wrapped = false;
            for (const auto& cell : term.line(id, scratch, wrapped)) {
                if (!cell.isContinuation()) st::term::appendCellText(out, cell, term.clusters());
            }
            if (!wrapped) out += '\n';
        }
        return QString::fromStdString(out);
    }
    QString ssh(quint16 port, st::ssh::ReconnectMode reconnect = st::ssh::ReconnectMode::Off) {
        SavedSession s;
        s.name = "server " + std::to_string(++m_counter);
        s.protocol = Protocol::Ssh;
        s.ssh.host = "127.0.0.1";
        s.ssh.port = port;
        s.ssh.username = "tester";
        s.ssh.reconnectMode = reconnect;
        auto created = m_manager->createSession(s);
        return created.ok() ? QString::fromStdString(created.value().id) : QString();
    }
    std::uint64_t idOf(LockScope scope, PaneId pane) { return scope == LockScope::Window ? m_window->windowId() : scope == LockScope::Pane ? pane : 0; }
    void lockLater(LockScope scope, PaneId pane, bool hide = true) {  // takes effect a moment later, like in the program
        LockService& locks = c().locks();
        if (scope == LockScope::Pane) locks.lockPanes({pane}, SecureString(kLockPassword), hide, {});
        else if (scope == LockScope::Window) locks.lockWindow(m_window->windowId(), SecureString(kLockPassword), hide, {});
        else locks.lockAll(SecureString(kLockPassword), hide, {});
    }
    bool unlock(LockScope scope, PaneId pane) {
        c().locks().unlock(scope, idOf(scope, pane), SecureString(kLockPassword), {});
        return QTest::qWaitFor([&] { return !c().hasLocks(); }, 5000);
    }
    static void scopes() {
        QTest::addColumn<int>("scope");
        QTest::newRow("pane") << static_cast<int>(LockScope::Pane);
        QTest::newRow("window") << static_cast<int>(LockScope::Window);
        QTest::newRow("all") << static_cast<int>(LockScope::All);
    }

private slots:
    void initTestCase() {
        if (sshtest::pythonWithAsyncssh().isEmpty() || sshtest::keygenPath().isEmpty()) QSKIP("python with asyncssh or ssh-keygen is missing");
        QVERIFY(m_passwordServer.start({"--host-key", m_dir.filePath("passwordkey"), "--password", kLogin, "--sftp-root", m_dir.path()}));
        QVERIFY(m_codeServer.start({"--host-key", m_dir.filePath("codekey"), "--kbdint"}));
        QVERIFY(sshtest::generateKey(m_dir.path(), QStringLiteral("otherkey"), QStringLiteral("ed25519")));
        const auto user = sshtest::generateKey(m_dir.path(), QStringLiteral("userkey"), QStringLiteral("ed25519"), QString::fromLatin1(kLogin));
        QVERIFY(user);
        QVERIFY(QFile::copy(user->publicPath, m_dir.filePath("authorized")));
        QVERIFY(m_keyServer.start({"--host-key", m_dir.filePath("keyserverkey"), "--authorized-keys", m_dir.filePath("authorized")}));
    }
    void init() {
        const QString n = QString::number(++m_counter);
        m_data = m_dir.filePath(QStringLiteral("data") + n);
        QVERIFY(QDir().mkpath(m_data));
        m_settings = std::make_unique<st::app::Settings>(m_dir.filePath(n + QStringLiteral(".ini")));
        auto opened = SessionManager::open(std::filesystem::path(m_dir.filePath(n + QStringLiteral(".db")).toStdWString()),
                                           std::make_shared<st::security::InMemoryCredentialStore>());
        QVERIFY(opened.ok());
        m_manager = std::move(opened).value();
        m_window = std::make_unique<MainWindow>(*m_settings);
        m_window->setDataDirectory(m_data);
        m_window->setSessionManager(m_manager.get());
        m_window->resize(1100, 700);
        m_window->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
        c().locks().setHashForTesting(quickHash);
    }
    void cleanup() {
        m_window.reset();
        m_manager.reset();
        m_settings.reset();
    }

    // ------------------------------------------------------------------------------------------------- terminals

    void aLockedSessionAsksNothing_data() {
        QTest::addColumn<int>("question");
        QTest::addColumn<int>("scope");
        QTest::addColumn<bool>("openFirst");
        const std::pair<const char*, int> questions[] = {{"new host key", NewHostKey}, {"changed host key", ChangedHostKey}, {"password", Password}, {"passphrase", Passphrase}, {"code", Code}};
        const std::pair<const char*, LockScope> scopesOf[] = {{"pane", LockScope::Pane}, {"window", LockScope::Window}, {"all", LockScope::All}};
        for (const auto& [name, q] : questions) {
            for (const auto& [scopeName, s] : scopesOf) {
                QTest::addRow("%s, %s, locked before", name, scopeName) << q << static_cast<int>(s) << false;
                QTest::addRow("%s, %s, already open", name, scopeName) << q << static_cast<int>(s) << true;
            }
        }
    }
    void aLockedSessionAsksNothing() {
        QFETCH(int, question);
        QFETCH(int, scope);
        QFETCH(bool, openFirst);
        const auto which = static_cast<LockScope>(scope);
        const bool code = question == Code;
        const quint16 port = code ? m_codeServer.port() : question == Passphrase ? m_keyServer.port() : m_passwordServer.port();
        if (question == Passphrase) trust(m_dir.filePath("keyserverkey"), port);
        if (question == ChangedHostKey) trust(m_dir.filePath("otherkey"), port);
        if (question == Password) trust(m_dir.filePath("passwordkey"), port);
        if (question == Code) trust(m_dir.filePath("codekey"), port);
        const QByteArray trusted = knownHostsBytes();
        const QString expected = question == NewHostKey ? QStringLiteral("New host key") : question == ChangedHostKey ? QStringLiteral("HOST KEY CHANGED")
                                 : question == Password ? QStringLiteral("Password") : question == Passphrase ? QStringLiteral("Key passphrase") : QStringLiteral("Authentication");
        Watch watch;
        PaneId p = kNoId;
        watch.forbidden = [&] { return c().hasLocks(); };
        int asked = 0;
        watch.answer = [&](QDialog* d) {
            ++asked;
            if (openFirst && asked == 1) {  // the question is open: now the lock starts; a half typed secret must be gone with it
                for (auto* field : d->findChildren<QLineEdit*>()) field->setText(QStringLiteral("half typed"));
                lockLater(which, p);
                return;
            }
            if (d->windowTitle().contains(QStringLiteral("host key"), Qt::CaseInsensitive)) {
                press(d, question == ChangedHostKey ? QStringLiteral("Replace the stored key and connect") : QStringLiteral("Accept and save"));
                return;
            }
            const auto fields = d->findChildren<QLineEdit*>();
            if (fields.size() == 2) {
                fields[0]->setText(QStringLiteral("tester"));
                fields[1]->setText(QStringLiteral("123456"));
            } else if (fields.size() == 1) {
                fields[0]->setText(QString::fromLatin1(kLogin));
            }
            d->accept();
        };
        const QString id = ssh(port);
        if (question == Passphrase) {
            auto s = m_manager->getSession(id.toStdString()).value();
            s.ssh.auth = SshAuthMethod::PublicKey;
            s.ssh.privateKeyPath = m_dir.filePath("userkey").toStdString();
            QVERIFY(m_manager->updateSession(s).ok());
        }
        QVERIFY(m_window->openSavedSession(id));
        p = ws().activePane();
        if (!openFirst) lockLater(which, p);
        QTRY_VERIFY_WITH_TIMEOUT(c().hasLocks(), 15000);
        QTest::qWait(openFirst ? 1200 : 3000);
        QVERIFY2(watch.faults.isEmpty(), qPrintable(QStringLiteral("asked over the lock: ") + watch.faults.join(QStringLiteral(" || "))));
        QCOMPARE(knownHostsBytes(), trusted);  // nothing was accepted, replaced or stored
        QVERIFY(status(p) != PaneStatus::Running);
        // Unlocked: it connects again by itself and asks as always.
        const qsizetype before = watch.seen.size();
        QVERIFY(unlock(which, p));
        QTRY_COMPARE_WITH_TIMEOUT(status(p), PaneStatus::Running, 20000);
        QVERIFY2(watch.seen.size() > before && watch.seen.at(before).startsWith(expected), qPrintable(watch.seen.join(QStringLiteral(" || "))));
        QVERIFY2(screen(p).contains(QStringLiteral("while it was locked")), qPrintable(screen(p)));  // the pane says what happened
        QVERIFY(watch.faults.isEmpty());
    }

    // The automatic reconnect does not try again and again behind the lock, and does not give up for good either.
    void anAutomaticReconnectWaitsForTheUnlock() {
        st::ssh::ReconnectSettings quick;
        quick.initialDelay = std::chrono::milliseconds(50);
        quick.maxDelay = std::chrono::milliseconds(100);
        c().setReconnectTiming(quick);
        Watch watch;
        watch.forbidden = [&] { return c().hasLocks(); };
        watch.answer = [](QDialog* d) {
            if (d->windowTitle() == QStringLiteral("New host key")) return press(d, QStringLiteral("Accept and save"));
            d->findChild<QLineEdit*>()->setText(QString::fromLatin1(kLogin));
            d->accept();
        };
        sshtest::PyServer server;
        QVERIFY(server.start({"--host-key", m_dir.filePath("dropkey"), "--password", kLogin}));
        const quint16 port = server.port();
        QVERIFY(m_window->openSavedSession(ssh(port, st::ssh::ReconnectMode::Automatic)));
        const PaneId p = ws().activePane();
        QTRY_COMPARE_WITH_TIMEOUT(status(p), PaneStatus::Running, 20000);
        lockLater(LockScope::All, p);
        QTRY_VERIFY(c().hasLocks());
        QSignalSpy states(&c(), &WorkspaceController::paneStatusChanged);
        server.stop();
        QTRY_VERIFY_WITH_TIMEOUT(status(p) != PaneStatus::Running, 10000);
        sshtest::PyServer again;
        QVERIFY(again.start({"--host-key", m_dir.filePath("dropkey"), "--password", kLogin, "--port", QString::number(port)}));
        QTest::qWait(3000);
        QVERIFY2(watch.faults.isEmpty(), qPrintable(watch.faults.join(QStringLiteral(" || "))));
        const qsizetype quiet = states.size();
        QTest::qWait(1000);
        QCOMPARE(states.size(), quiet);  // one attempt that needed an answer, then silence
        QVERIFY(unlock(LockScope::All, p));
        QTRY_COMPARE_WITH_TIMEOUT(status(p), PaneStatus::Running, 20000);
    }

    // ---------------------------------------------------------------------------- the saved password in clear text

    void theCleartextQuestionWaits_data() {
        QTest::addColumn<int>("scope");
        QTest::addColumn<bool>("openFirst");
        for (const bool first : {false, true}) {
            QTest::addRow("pane, %s", first ? "already open" : "locked before") << static_cast<int>(LockScope::Pane) << first;
            QTest::addRow("window, %s", first ? "already open" : "locked before") << static_cast<int>(LockScope::Window) << first;
            QTest::addRow("all, %s", first ? "already open" : "locked before") << static_cast<int>(LockScope::All) << first;
        }
    }
    void theCleartextQuestionWaits() {
        QFETCH(int, scope);
        QFETCH(bool, openFirst);
        const auto which = static_cast<LockScope>(scope);
        PromptingPeer peer;
        peer.setDelay(openFirst ? 0 : 400);
        const PaneId p = openRaw(peer.port());
        Watch watch;
        watch.forbidden = [&] { return c().hasLocks(); };
        int asked = 0;
        watch.answer = [&](QDialog* d) {
            if (++asked == 1 && openFirst) return lockLater(which, p);
            press(d, QStringLiteral("Send it"));
        };
        if (!openFirst) lockLater(which, p);
        QTRY_VERIFY_WITH_TIMEOUT(c().hasLocks(), 10000);
        QTest::qWait(1200);
        QVERIFY2(watch.faults.isEmpty(), qPrintable(watch.faults.join(QStringLiteral(" || "))));
        QCOMPARE(peer.received(), QByteArray());
        QVERIFY(unlock(which, p));
        QTRY_COMPARE_WITH_TIMEOUT(peer.received(), QByteArray(kLogin) + "\r", 10000);
        QCOMPARE(peer.connections(), 1);  // the connection was there all the time
        QTRY_COMPARE(c().logonRunner(p)->state(), LogonRunner::State::Done);
    }

    // The device did not wait that long: the connection is made again after unlocking, and asks then.
    void aLoginThatRanOutOfTimeIsMadeAgain() {
        PromptingPeer peer;
        peer.setDelay(300);
        const PaneId p = openRaw(peer.port());
        Watch watch;
        watch.forbidden = [&] { return c().hasLocks(); };
        watch.answer = [&](QDialog* d) { press(d, QStringLiteral("Send it")); };
        lockLater(LockScope::Pane, p);
        QTRY_VERIFY(c().hasLocks());
        QTest::qWait(900);
        peer.hangUp();
        QTRY_VERIFY_WITH_TIMEOUT(status(p) == PaneStatus::Disconnected || status(p) == PaneStatus::Failed, 10000);
        QCOMPARE(peer.connections(), 1);
        QVERIFY(unlock(LockScope::Pane, p));
        QTRY_COMPARE_WITH_TIMEOUT(peer.received(), QByteArray(kLogin) + "\r", 10000);
        QCOMPARE(peer.connections(), 2);
        QVERIFY2(watch.faults.isEmpty(), qPrintable(watch.faults.join(QStringLiteral(" || "))));
    }

    // Found while writing the tests above: the connection can end, and the pane can go, while the question is open.
    void theCleartextQuestionSurvivesTheEndOfItsPane() {
        PromptingPeer peer;
        const PaneId p = openRaw(peer.port());
        Watch watch;
        bool closed = false;
        watch.answer = [&](QDialog* d) {
            c().closePane(p);
            closed = true;
            QTimer::singleShot(50, d, [d] { press(d, QStringLiteral("Send it")); });
        };
        QTRY_VERIFY_WITH_TIMEOUT(closed, 10000);
        QTest::qWait(300);
        QCOMPARE(peer.received(), QByteArray());
        QVERIFY(ws().pane(p) == nullptr);
    }

    // ------------------------------------------------------------------------------------------- file transfers

    void aTransferOfferWaits_data() { scopes(); }
    void aTransferOfferWaits() {
        QFETCH(int, scope);
        const auto which = static_cast<LockScope>(scope);
        SendingPeer peer;
        const PaneId p = openRaw(peer.port(), false);
        QTRY_VERIFY_WITH_TIMEOUT(status(p) == PaneStatus::Running, 10000);
        Watch watch;
        watch.forbidden = [&] { return c().hasLocks(); };
        int asked = 0;
        watch.answer = [&](QDialog* d) {
            if (++asked == 1) return lockLater(which, p);
            press(d, QStringLiteral("Decline"));
        };
        peer.go();
        QTRY_VERIFY_WITH_TIMEOUT(c().hasLocks(), 10000);
        QTest::qWait(1200);
        QVERIFY2(watch.faults.isEmpty(), qPrintable(watch.faults.join(QStringLiteral(" || "))));
        QCOMPARE(peer.received(), QByteArray());  // no answer, not even a refusal
        QVERIFY(c().terminal(p)->transfer()->phase() == TerminalTransfer::Phase::Offered);
        QVERIFY(unlock(which, p));
        QTRY_COMPARE_WITH_TIMEOUT(asked, 2, 5000);
        QTRY_VERIFY(peer.received().contains(QByteArray(5, '\x18')));
        QVERIFY(c().terminal(p)->transfer()->phase() == TerminalTransfer::Phase::Idle);
    }

    void aReceivedFileWaits_data() { scopes(); }
    void aReceivedFileWaits() {
        QFETCH(int, scope);
        const auto which = static_cast<LockScope>(scope);
        SendingPeer peer;
        const PaneId p = openRaw(peer.port(), false);
        QTRY_VERIFY_WITH_TIMEOUT(status(p) == PaneStatus::Running, 10000);
        Watch watch;
        watch.forbidden = [&] { return c().hasLocks(); };
        int asked = 0;
        watch.answer = [&](QDialog* d) {
            QVERIFY2(textOf(d).contains(QStringLiteral("report.txt")), qPrintable(textOf(d)));
            if (++asked == 1) return lockLater(which, p);  // a running transfer goes on while it is locked, but nobody can say yes
            press(d, QStringLiteral("Receive"));
        };
        const QString folder = m_data + QStringLiteral("/received");
        QVERIFY(QDir().mkpath(folder));
        c().setTransferAutoDetect(false);
        QVERIFY(c().terminal(p)->transfer()->startReceive(st::xfer::Kind::Zmodem, folder));
        peer.go();
        QTRY_VERIFY_WITH_TIMEOUT(c().hasLocks(), 10000);
        QTest::qWait(1500);
        QVERIFY2(watch.faults.isEmpty(), qPrintable(watch.faults.join(QStringLiteral(" || "))));
        QVERIFY(QDir(folder).entryList(QDir::Files | QDir::Hidden).isEmpty());
        QVERIFY(unlock(which, p));
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo(folder + QStringLiteral("/report.txt")).size() == 5000, 20000);
        QCOMPARE(asked, 2);
    }

    // ------------------------------------------------------------------------------- SFTP, port forwarding, editing

    void anSftpBrowserInALockedWindowAsksNothing_data() {
        QTest::addColumn<int>("scope");
        QTest::addColumn<bool>("openFirst");
        for (const bool first : {false, true}) {
            QTest::addRow("window, %s", first ? "already open" : "locked before") << static_cast<int>(LockScope::Window) << first;
            QTest::addRow("all, %s", first ? "already open" : "locked before") << static_cast<int>(LockScope::All) << first;
        }
    }
    void anSftpBrowserInALockedWindowAsksNothing() {
        QFETCH(int, scope);
        QFETCH(bool, openFirst);
        const auto which = static_cast<LockScope>(scope);
        Watch watch;
        watch.forbidden = [&] { return c().hasLocks(); };
        int asked = 0;
        watch.answer = [&](QDialog* d) {
            if (++asked == 1 && openFirst) return lockLater(which, kNoId);
            if (d->windowTitle() == QStringLiteral("New host key")) return press(d, QStringLiteral("Accept and save"));
            d->findChild<QLineEdit*>()->setText(QString::fromLatin1(kLogin));
            d->accept();
        };
        const auto id = m_window->app().sftp().openForSaved(ssh(m_passwordServer.port()));
        QVERIFY(id);
        // The other window is in front and open: the browser's own window decides.
        if (which == LockScope::Window) (void)m_window->app().newWindow();
        if (!openFirst) lockLater(which, kNoId);
        QTRY_VERIFY_WITH_TIMEOUT(c().hasLocks(), 15000);
        QTest::qWait(1500);
        QVERIFY2(watch.faults.isEmpty(), qPrintable(watch.faults.join(QStringLiteral(" || "))));
        QCOMPARE(knownHostsBytes(), QByteArray());
        QVERIFY(unlock(which, kNoId));
        QTRY_VERIFY_WITH_TIMEOUT(m_window->app().sftp().browser(*id)->isReady(), 20000);
    }

    void portForwardingInALockedWindowAsksNothing() {
        SavedSession s;
        s.name = "forward";
        s.protocol = Protocol::Ssh;
        s.ssh.host = "127.0.0.1";
        s.ssh.port = m_passwordServer.port();
        s.ssh.username = "tester";
        const QString sid = QString::fromStdString(m_manager->createSession(s).value().id);
        Watch watch;
        watch.forbidden = [&] { return c().hasLocks(); };
        watch.answer = [&](QDialog* d) {
            if (d->windowTitle() == QStringLiteral("New host key")) return press(d, QStringLiteral("Accept and save"));
            d->findChild<QLineEdit*>()->setText(QString::fromLatin1(kLogin));
            d->accept();
        };
        QVERIFY(m_window->app().forwarding().openForSaved(sid));
        lockLater(LockScope::Window, kNoId);
        QTRY_VERIFY(c().hasLocks());
        QTest::qWait(1500);
        QVERIFY2(watch.faults.isEmpty(), qPrintable(watch.faults.join(QStringLiteral(" || "))));
        QCOMPARE(knownHostsBytes(), QByteArray());
        QVERIFY(unlock(LockScope::Window, kNoId));
        QTRY_COMPARE_WITH_TIMEOUT(watch.seen.size(), 2, 20000);  // host key, then password
        QTRY_VERIFY_WITH_TIMEOUT(m_window->app().forwarding().connection(sid)->state() == st::forwarding::ServiceState::Ready, 20000);
    }

    void messagesOfTheSftpBrowserWait() {
        trust(m_dir.filePath("passwordkey"), m_passwordServer.port());
        Watch watch;
        watch.forbidden = [&] { return c().hasLocks(); };
        watch.answer = [&](QDialog* d) {
            if (auto* field = d->findChild<QLineEdit*>()) field->setText(QString::fromLatin1(kLogin));
            d->accept();
        };
        const auto id = m_window->app().sftp().openForSaved(ssh(m_passwordServer.port()));
        QVERIFY(id);
        SftpBrowser* browser = m_window->app().sftp().browser(*id);
        QTRY_VERIFY_WITH_TIMEOUT(browser->isReady(), 20000);
        lockLater(LockScope::Window, kNoId);
        QTRY_VERIFY(c().hasLocks());
        const qsizetype before = watch.seen.size();
        st::sftp::SftpFileInfo folder;  // a message that comes while the window is locked
        folder.name = "it went wrong";
        folder.type = st::sftp::SftpFileType::Directory;
        QVERIFY(!browser->remoteEditor()->edit(folder, st::sftp::SftpPath::root()));
        QTest::qWait(1000);
        QVERIFY2(watch.faults.isEmpty(), qPrintable(watch.faults.join(QStringLiteral(" || "))));
        QCOMPARE(watch.seen.size(), before);
        QVERIFY(unlock(LockScope::Window, kNoId));
        QTRY_VERIFY(watch.seen.size() > before && watch.seen.last().contains(QStringLiteral("it went wrong")));
    }

    // Saved in the editor while the window is locked, and changed on the server as well: nobody decides for the user.
    void theChangedFileQuestionWaits_data() {
        QTest::addColumn<bool>("openFirst");
        QTest::newRow("locked before") << false;
        QTest::newRow("already open") << true;
    }
    void theChangedFileQuestionWaits() {
        QFETCH(bool, openFirst);
        trust(m_dir.filePath("passwordkey"), m_passwordServer.port());
        const QString remote = m_dir.filePath(openFirst ? "shared2.txt" : "shared1.txt");
        const auto write = [](const QString& path, const QByteArray& text) {
            QFile f(path);
            return f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(text) == text.size();
        };
        const auto read = [](const QString& path) {
            QFile f(path);
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        };
        QVERIFY(write(remote, "first"));
        Watch watch;
        watch.forbidden = [&] { return c().hasLocks(); };
        int asked = 0;
        watch.answer = [&](QDialog* d) {
            if (auto* field = d->findChild<QLineEdit*>()) {
                field->setText(QString::fromLatin1(kLogin));
                return d->accept();
            }
            if (++asked == 1 && openFirst) return lockLater(LockScope::Window, kNoId);
            press(d, QStringLiteral("Overwrite the Server's Version"));
        };
        const auto id = m_window->app().sftp().openForSaved(ssh(m_passwordServer.port()));
        QVERIFY(id);
        SftpBrowser* browser = m_window->app().sftp().browser(*id);
        browser->remoteEditor()->hooks().launch = [](const QString&) { return QString(); };
        QTRY_VERIFY_WITH_TIMEOUT(browser->isReady(), 20000);
        st::sftp::SftpFileInfo info;
        info.name = QFileInfo(remote).fileName().toStdString();
        info.type = st::sftp::SftpFileType::Regular;
        info.size = 5;
        const auto path = st::sftp::SftpPath::root().child(info.name);
        QVERIFY(path);
        QSignalSpy opened(browser->remoteEditor(), &RemoteEditManager::opened);
        QVERIFY(browser->remoteEditor()->edit(info, *path));
        QTRY_COMPARE_WITH_TIMEOUT(opened.count(), 1, 20000);
        const QString local = opened.first().at(1).toString();
        QVERIFY(write(remote, "changed by somebody else"));
        if (!openFirst) {
            lockLater(LockScope::Window, kNoId);
            QTRY_VERIFY(c().hasLocks());
        }
        QVERIFY(write(local, "my own version of it"));
        QTRY_VERIFY_WITH_TIMEOUT(c().hasLocks(), 20000);
        QTest::qWait(2500);
        QVERIFY2(watch.faults.isEmpty(), qPrintable(watch.faults.join(QStringLiteral(" || "))));
        QCOMPARE(read(remote), QByteArray("changed by somebody else"));
        QVERIFY(unlock(LockScope::Window, kNoId));
        QTRY_COMPARE_WITH_TIMEOUT(read(remote), QByteArray("my own version of it"), 20000);
        QCOMPARE(asked, openFirst ? 2 : 1);
    }

    // ----------------------------------------------------------------------------- not dialogs, and what is left out

    void reconnectInAskModeCannotBeAnswered_data() {
        QTest::addColumn<int>("scope");
        QTest::addColumn<bool>("hide");
        for (const bool hide : {true, false}) {
            QTest::addRow("pane, %s", hide ? "hidden" : "readable") << static_cast<int>(LockScope::Pane) << hide;
            QTest::addRow("window, %s", hide ? "hidden" : "readable") << static_cast<int>(LockScope::Window) << hide;
            QTest::addRow("all, %s", hide ? "hidden" : "readable") << static_cast<int>(LockScope::All) << hide;
        }
    }
    void reconnectInAskModeCannotBeAnswered() {
        QFETCH(int, scope);
        QFETCH(bool, hide);
        const auto which = static_cast<LockScope>(scope);
        PromptingPeer peer;
        SavedSession s;
        s.name = "ask mode";
        s.protocol = Protocol::RawTcp;
        s.raw.host = "127.0.0.1";
        s.raw.port = peer.port();
        s.raw.reconnectMode = st::ssh::ReconnectMode::Ask;
        QVERIFY(m_window->openSavedSession(QString::fromStdString(m_manager->createSession(s).value().id)));
        const PaneId p = ws().activePane();
        QTRY_COMPARE_WITH_TIMEOUT(status(p), PaneStatus::Running, 10000);
        lockLater(which, p, hide);
        QTRY_VERIFY(c().hasLocks());
        peer.hangUp();
        QTRY_VERIFY_WITH_TIMEOUT(c().reconnectScheduler(p) != nullptr && c().reconnectScheduler(p)->phase() == ReconnectScheduler::Phase::Asking, 10000);
        auto* bar = m_window->workspaceView()->frameFor(p)->findChild<ReconnectBar*>();
        QVERIFY(bar != nullptr);
        for (auto* button : {bar->reconnectButton(), bar->cancelButton()}) {
            QVERIFY(!button->isEnabled());
            button->click();
        }
        QTest::qWait(300);
        QCOMPARE(c().reconnectScheduler(p)->phase(), ReconnectScheduler::Phase::Asking);
        QCOMPARE(peer.connections(), 1);
        QVERIFY(unlock(which, p));
        QVERIFY(bar->reconnectButton()->isEnabled());
        bar->reconnectButton()->click();
        QTRY_COMPARE_WITH_TIMEOUT(peer.connections(), 2, 10000);
    }

    // A dialog of a window that is not modal for the whole program, and a lock from another window.
    void aDialogThatIsOpenWhenItsWindowIsLockedIsCancelled() {
        auto* box = new QMessageBox(QMessageBox::Warning, QStringLiteral("Edited Files Not Uploaded"), QStringLiteral("?"), QMessageBox::Discard | QMessageBox::Cancel, m_window.get());
        box->setAttribute(Qt::WA_DeleteOnClose);
        bool finished = false, discarded = false;
        connect(box, &QMessageBox::finished, this, [&, box] {
            finished = true;
            discarded = box->clickedButton() == box->button(QMessageBox::Discard);
        });
        box->open();
        lockLater(LockScope::All, kNoId);
        QTRY_VERIFY(c().hasLocks());
        QTRY_VERIFY_WITH_TIMEOUT(finished, 2000);
        QVERIFY(!discarded);
        QVERIFY(unlock(LockScope::All, kNoId));
    }

    void theNotificationAreaOpensNothingOverALock() {
        TrayController::setAvailableForTesting(true);
        m_window->app().tray().configure(true, true);
        Watch watch;
        watch.forbidden = [&] { return c().hasLocks(); };
        QVERIFY(!ssh(m_passwordServer.port()).isEmpty());
        lockLater(LockScope::All, kNoId);
        QTRY_VERIFY(c().hasLocks());
        const std::size_t windows = ws().windows().size();
        QMenu* menu = m_window->app().tray().menu();
        QVERIFY(menu != nullptr);
        emit menu->aboutToShow();
        std::function<void(QMenu*)> all = [&](QMenu* m) {
            const auto actions = m->actions();
            for (QAction* a : actions) {
                if (a->menu() != nullptr) all(a->menu());
                else if (!a->isSeparator()) a->trigger();
            }
        };
        all(menu);
        QTest::qWait(900);
        QVERIFY2(watch.faults.isEmpty(), qPrintable(watch.faults.join(QStringLiteral(" || "))));
        QCOMPARE(ws().windows().size(), windows);
        QVERIFY(ws().tabs().empty());
        for (auto* b : m_window->findChildren<QMessageBox*>(QStringLiteral("lockedQuit"))) b->close();
        QVERIFY(unlock(LockScope::All, kNoId));
        m_window->app().tray().configure(false, false);
        TrayController::setAvailableForTesting(std::nullopt);
    }

private:
    PaneId openRaw(int port, bool logon = true) {
        SavedSession s;
        s.name = "device " + std::to_string(++m_counter);
        s.protocol = Protocol::RawTcp;
        s.raw.host = "127.0.0.1";
        s.raw.port = port;
        if (logon) {
            LogonAction a;
            a.expect = "Password:";
            a.timeoutMs = 60000;
            a.sendKind = LogonSendKind::SavedSecret;
            s.raw.logonActions = {a};
        }
        const std::string id = m_manager->createSession(s).value().id;
        if (logon && !m_manager->setSecret(id, SecureString(kLogin)).ok()) return kNoId;
        m_window->openSavedSession(QString::fromStdString(id));
        return ws().activePane();
    }
};

QTEST_MAIN(LockQuestionsTest)
#include "test_lock_questions.moc"
