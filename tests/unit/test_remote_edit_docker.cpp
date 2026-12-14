// Phase 12 part 5: editing remote files from the SFTP browser against a real Linux OpenSSH server (Docker).
// Download into the private folder, upload every save through a temporary name and a rename (permissions kept), the
// remote-changed question, hostile remote names, a connection lost during an upload, and the folder's removal.
// Skips itself when Docker is not running.
#include <QCryptographicHash>
#include <QItemSelectionModel>
#include <QSignalSpy>
#include <QTableView>
#include <QTemporaryDir>
#include <QtTest>

#include "platform/windows/PrivateFile.h"
#include "security/InMemoryCredentialStore.h"
#include "sessions/SessionManager.h"
#include "sftp/SftpConnection.h"
#include "sftp/SftpDirectoryModel.h"
#include "ssh_fixture.h"
#include "app/Settings.h"
#include "ui/MainWindow.h"
#include "ui/RemoteEditor.h"
#include "ui/SftpBrowser.h"
#include "ui/SftpController.h"

using namespace sshtest;
using namespace std::chrono_literals;
using st::sftp::SftpPath;
using st::ui::RemoteChangedChoice;

namespace {
const QString kDir = QStringLiteral("/home/tester/edit");
bool dropConnections(const DockerSshd& c) { return c.exec("pkill -f 'sshd: teste[r]'; true", true).ok(); }
}  // namespace

class TestRemoteEditDocker : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    std::optional<KeyPair> m_key;
    DockerSshd m_srv;
    std::unique_ptr<st::sessions::SessionManager> m_manager;
    std::string m_sessionId;

    // Per test
    std::unique_ptr<st::ui::SftpController> m_c;
    st::ui::SftpController::Id m_id = 0;
    QStringList m_launched, m_reports;
    int m_asked = 0;
    RemoteChangedChoice m_answer = RemoteChangedChoice::KeepRemote;

    std::unique_ptr<st::ui::MainWindow> m_window;  // Phase 13: when set, its SftpController is used

    st::ui::SftpController* ctl() const { return m_window ? &m_window->sftp() : m_c.get(); }
    st::ui::SftpBrowser* browser() const { return ctl()->browser(m_id); }
    st::ui::RemoteEditManager* editor() const { return browser()->remoteEditor(); }

    bool openBrowser() {
        if (!m_window) {
            m_c = std::make_unique<st::ui::SftpController>();
            m_c->setSessionManager(m_manager.get());
        }
        st::ssh::ReconnectSettings timing;
        timing.initialDelay = 300ms;
        timing.maxDelay = 2000ms;
        timing.jitter = 0.0;
        ctl()->setReconnectTiming(timing);
        const auto id = ctl()->openForSaved(QString::fromStdString(m_sessionId));
        if (!id) return false;
        m_id = *id;
        m_launched.clear();
        m_reports.clear();
        m_asked = 0;
        auto& hooks = editor()->hooks();
        hooks.launch = [this](const QString& file) {
            m_launched << file;
            return QString();
        };
        hooks.report = [this](const QString&, const QString& text) { m_reports << text; };
        hooks.remoteChanged = [this](const QString&) {
            ++m_asked;
            return m_answer;
        };
        browser()->dialogs().report = [this](const QString&, const QString& text) { m_reports << text; };
        editor()->setDebounceMs(150);
        if (!QTest::qWaitFor([&] { return browser()->isReady(); }, 30000)) return false;
        browser()->navigate(*SftpPath::parse(kDir.toStdString()));
        return QTest::qWaitFor([&] { return browser()->currentPath().str() == kDir.toStdString() && browser()->directoryModel()->rowCount() > 0; }, 30000);
    }
    void closeBrowser() {
        if (m_window) {
            if (auto* b = browser()) b->remoteEditor()->discardAll();
            m_window.reset();
        }
        if (m_c) {
            // Phase 13: shutdown keeps unsaved edits for the next start; the tests drop theirs so none pile up.
            if (auto* b = m_c->browser(m_id)) b->remoteEditor()->discardAll();
            m_c->shutdown();
            m_c.reset();
        }
        QTest::qWait(50);
    }
    bool select(const QString& name) {
        browser()->refresh();
        int row = -1;
        if (!QTest::qWaitFor([&] { return (row = browser()->directoryModel()->rowOf(name.toStdString())) >= 0; }, 15000)) return false;
        browser()->directoryView()->selectionModel()->select(browser()->directoryModel()->index(row, 0),
                                                              QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
        return true;
    }
    std::optional<QByteArray> remote(const QString& name) const {
        const auto r = m_srv.exec(QStringLiteral("base64 -w0 '%1/%2'").arg(kDir, name));
        if (!r.ok()) return std::nullopt;
        return QByteArray::fromBase64(r.out.trimmed());
    }
    bool putRemote(const QString& name, const QByteArray& data, const QString& mode = QStringLiteral("644")) const {
        return m_srv.exec(QStringLiteral("printf '%s' '%1' | base64 -d > '%2/%3' && chmod %4 '%2/%3'")
                              .arg(QString::fromLatin1(data.toBase64()), kDir, name, mode)).ok();
    }
    QStringList remoteListing() const {
        return QString::fromUtf8(m_srv.exec(QStringLiteral("ls -A '%1'").arg(kDir)).out).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    }
    static bool writeLocal(const QString& path, const QByteArray& data) {
        QFile f(path);
        return f.open(QIODevice::WriteOnly | QIODevice::Truncate) && f.write(data) == data.size();
    }
    // A root probe inside the container (Phase 13): waits for the upload temporary of `name`, then stops (STOP) or kills
    // (KILL) every sshd process of `tester`, records the temporary's permission bits and whether the account `nobody`
    // can read it, lets a stopped upload go on (CONT) and writes "<mode> READABLE|DENIED" (or NOTSEEN) to `out`.
    static QString probeScript(const QString& name, const QString& signal, const QString& out) {
        return QStringLiteral(
                   "rm -f %3; i=0; while [ $i -lt 60000 ]; do "
                   "for f in %1/.%2.*.stpart; do if [ -e \"$f\" ]; then "
                   "pkill -%4 -f 'sshd: teste[r]'; m=$(stat -c %a \"$f\"); "
                   "if su -s /bin/sh nobody -c \"cat '$f' >/dev/null 2>&1\"; then r=READABLE; else r=DENIED; fi; "
                   "if [ %4 = STOP ]; then sleep 1; pkill -CONT -f 'sshd: teste[r]'; fi; "
                   "echo \"$m $r\" > %3; exit 0; fi; done; i=$((i+1)); usleep 1000; done; echo NOTSEEN > %3")
            .arg(kDir, name, out, signal);
    }
    // Saves `mib` MiB into `local` the way editors do (a new file renamed over the old one); `sum` = its SHA-256.
    static bool saveLarge(const QString& local, int mib, char fill, QByteArray* sum) {
        QCryptographicHash h(QCryptographicHash::Sha256);
        {
            QFile f(local + QStringLiteral(".new~"));
            if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
            for (int i = 0; i < mib; ++i) {
                const QByteArray block(1024 * 1024, static_cast<char>(fill + i % 7));
                if (f.write(block) != block.size()) return false;
                h.addData(block);
            }
        }
        *sum = h.result().toHex();
        return QFile::remove(local) && QFile::rename(local + QStringLiteral(".new~"), local);
    }
    // Opens a browser, edits `name` and leaves it with a change that was not uploaded: the server's version changed
    // ("theirs") and the user kept it, so the local copy ("mine") differs from the last uploaded version.
    bool makeUnsaved(const QString& name, QString& local, bool save = true) {
        if (!putRemote(name, "base\n") || !openBrowser() || !openForEdit(name, local)) return false;
        QTest::qWait(1100);
        if (!putRemote(name, "theirs\n")) return false;
        if (!save) return true;
        m_answer = RemoteChangedChoice::KeepRemote;
        if (!writeLocal(local, "mine\n")) return false;
        if (!QTest::qWaitFor([&] { return m_asked == 1; }, 30000)) return false;
        return QTest::qWaitFor([&] { return !editor()->isBusy() && editor()->unsavedEdits().size() == 1; }, 10000);
    }
    bool openForEdit(const QString& name, QString& local) {
        QSignalSpy opened(editor(), &st::ui::RemoteEditManager::opened);
        if (!select(name) || !browser()->editSelected()) return false;
        if (!opened.wait(30000)) return false;
        local = opened.at(0).at(1).toString();
        return true;
    }

private slots:
    void initTestCase() {
        QString why;
        if (!DockerSshd::available(&why)) QSKIP(qPrintable("Docker remote editing tests need Docker: " + why));
        QVERIFY(m_dir.isValid());
        m_key = generateKey(m_dir.path(), "edit_ed25519", "ed25519");
        QVERIFY(m_key);
        QVERIFY(m_srv.start(*m_key));
        QVERIFY(m_srv.exec(QStringLiteral("mkdir -p '%1'").arg(kDir)).ok());
        auto opened = st::sessions::SessionManager::open(std::filesystem::path(m_dir.path().toStdWString()) / L"e.db",
                                                         std::make_shared<st::security::InMemoryCredentialStore>());
        QVERIFY(opened.ok());
        m_manager = std::move(opened).value();
        st::sessions::SavedSession s;
        s.name = "edit";
        s.protocol = st::sessions::Protocol::Ssh;
        s.ssh.host = "127.0.0.1";
        s.ssh.port = m_srv.port();
        s.ssh.username = "tester";
        s.ssh.auth = st::sessions::SshAuthMethod::PublicKey;
        s.ssh.privateKeyPath = m_key->privatePath.toStdString();
        s.ssh.hostKeyPolicy = st::sessions::KnownHostPolicy::AcceptNew;
        s.ssh.reconnectMode = st::ssh::ReconnectMode::Automatic;
        s.ssh.reconnectMaxAttempts = 20;
        m_sessionId = m_manager->createSession(s).value().id;
    }
    void cleanup() {
        (void)m_srv.unpause();  // a test that paused the server and failed half-way
        closeBrowser();
    }
    void cleanupTestCase() {
        closeBrowser();
        m_srv.stop();
        m_manager.reset();
    }

    void editUploadsEverySaveKeepingPermissions() {
        QVERIFY(putRemote(QStringLiteral("run.sh"), "#!/bin/sh\necho one\n", QStringLiteral("750")));
        QVERIFY(openBrowser());
        QString local;
        QVERIFY(openForEdit(QStringLiteral("run.sh"), local));
        QCOMPARE(m_launched, QStringList{local});
        QFile f(local);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), QByteArray("#!/bin/sh\necho one\n"));
        f.close();
        // Private: the folder has a single entry (this user), the file inherits it.
        const QString folder = editor()->folder();
        QVERIFY(local.startsWith(folder));
        std::string why;
        QVERIFY2(st::platform::win::isUserOnlyFile(QDir::toNativeSeparators(folder).toStdWString(), &why), why.c_str());
        QVERIFY2(st::platform::win::isUserOnlyFile(QDir::toNativeSeparators(local).toStdWString(), &why, true), why.c_str());
        // A live folder survives the stale-folder clean-up of another start.
        (void)st::ui::RemoteEditManager::removeStaleFolders();
        QVERIFY(QFileInfo::exists(local));

        QSignalSpy uploaded(editor(), &st::ui::RemoteEditManager::uploaded);
        QVERIFY(writeLocal(local, "#!/bin/sh\necho two\n"));
        QVERIFY(uploaded.wait(30000));
        QCOMPARE(uploaded.at(0).at(1).toBool(), true);
        QCOMPARE(*remote(QStringLiteral("run.sh")), QByteArray("#!/bin/sh\necho two\n"));
        QCOMPARE(m_srv.exec(QStringLiteral("stat -c %a '%1/run.sh'").arg(kDir)).out.trimmed(), QByteArray("750"));
        QCOMPARE(m_srv.exec(QStringLiteral("sh '%1/run.sh'").arg(kDir)).out.trimmed(), QByteArray("two"));
        QCOMPARE(remoteListing(), QStringList{QStringLiteral("run.sh")});  // no temporary left behind

        // Saving the same bytes again uploads nothing; a real change uploads again.
        QVERIFY(writeLocal(local, "#!/bin/sh\necho two\n"));
        QTest::qWait(1500);
        QCOMPARE(uploaded.size(), 1);
        QVERIFY(writeLocal(local, "#!/bin/sh\necho three\n"));
        QTRY_COMPARE_WITH_TIMEOUT(uploaded.size(), 2, 30000);
        QCOMPARE(*remote(QStringLiteral("run.sh")), QByteArray("#!/bin/sh\necho three\n"));
        QCOMPARE(m_asked, 0);

        // Closing the browser removes the private folder.
        closeBrowser();
        QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(folder), 10000);
    }

    void editorsThatReplaceTheFileAreFollowed() {
        QVERIFY(putRemote(QStringLiteral("swap.txt"), "first\n"));
        QVERIFY(openBrowser());
        QString local;
        QVERIFY(openForEdit(QStringLiteral("swap.txt"), local));
        QSignalSpy uploaded(editor(), &st::ui::RemoteEditManager::uploaded);
        // Save by writing a new file and renaming it over the old one (what many editors do).
        const QString temp = local + QStringLiteral(".tmp~");
        QVERIFY(writeLocal(temp, "second\n"));
        QVERIFY(QFile::remove(local));
        QVERIFY(QFile::rename(temp, local));
        QVERIFY(uploaded.wait(30000));
        QCOMPARE(*remote(QStringLiteral("swap.txt")), QByteArray("second\n"));
        // And again: the watch on the new file still works.
        QVERIFY(writeLocal(local, "third\n"));
        QTRY_COMPARE_WITH_TIMEOUT(uploaded.size(), 2, 30000);
        QCOMPARE(*remote(QStringLiteral("swap.txt")), QByteArray("third\n"));
    }

    void hostileRemoteNamesAreRefused() {
        // Names Linux allows but Windows must not get: a backslash (a path on Windows), device names, reserved
        // characters, a control character, a trailing dot.
        const QStringList names = {QStringLiteral("..\\..\\evil.txt"), QStringLiteral("CON.txt"), QStringLiteral("nul"),
                                   QStringLiteral("a:b.txt"), QStringLiteral("x*y"), QStringLiteral("tab\there"),
                                   QStringLiteral("trailing.")};
        for (const QString& n : names) QVERIFY(m_srv.exec(QStringLiteral("printf x > \"%1/%2\"").arg(kDir, n)).ok());
        QVERIFY(openBrowser());
        for (const QString& n : names) {
            m_reports.clear();
            QVERIFY2(select(n), qPrintable(n));
            QVERIFY2(!browser()->editSelected(), qPrintable(n));
            QCOMPARE(m_reports.size(), 1);
            QVERIFY(m_reports[0].contains(QStringLiteral("not a safe file name")));
        }
        QCOMPARE(editor()->count(), 0);
        QVERIFY(editor()->folder().isEmpty());  // nothing was created locally
        QVERIFY(m_launched.isEmpty());
        // A directory is not edited either.
        QVERIFY(m_srv.exec(QStringLiteral("mkdir -p '%1/sub'").arg(kDir)).ok());
        QVERIFY(select(QStringLiteral("sub")));
        QVERIFY(!browser()->editSelected());
        for (const QString& n : names) (void)m_srv.exec(QStringLiteral("rm -f \"%1/%2\"").arg(kDir, n));
        (void)m_srv.exec(QStringLiteral("rmdir '%1/sub'").arg(kDir));
    }

    void remoteChangeInBetweenAsks() {
        QVERIFY(putRemote(QStringLiteral("shared.conf"), "a=1\n"));
        QVERIFY(openBrowser());
        QString local;
        QVERIFY(openForEdit(QStringLiteral("shared.conf"), local));
        // Someone else changes the file on the server.
        QTest::qWait(1100);  // a different modification second as well
        QVERIFY(putRemote(QStringLiteral("shared.conf"), "a=1\nb=2 (theirs)\n"));
        QSignalSpy uploaded(editor(), &st::ui::RemoteEditManager::uploaded);
        QSignalSpy messages(editor(), &st::ui::RemoteEditManager::message);

        m_answer = RemoteChangedChoice::KeepRemote;
        QVERIFY(writeLocal(local, "a=1\nc=3 (mine)\n"));
        QTRY_COMPARE_WITH_TIMEOUT(m_asked, 1, 30000);
        QTest::qWait(1000);
        QCOMPARE(uploaded.size(), 0);
        QCOMPARE(*remote(QStringLiteral("shared.conf")), QByteArray("a=1\nb=2 (theirs)\n"));

        // Saving again asks again; this time the user overwrites.
        m_answer = RemoteChangedChoice::Overwrite;
        QVERIFY(writeLocal(local, "a=1\nc=3 (mine, again)\n"));
        QVERIFY(uploaded.wait(30000));
        QCOMPARE(m_asked, 2);
        QCOMPARE(*remote(QStringLiteral("shared.conf")), QByteArray("a=1\nc=3 (mine, again)\n"));
        // After our own upload the new remote version is the base: the next save does not ask.
        QVERIFY(writeLocal(local, "a=1\nd=4\n"));
        QTRY_COMPARE_WITH_TIMEOUT(uploaded.size(), 2, 30000);
        QCOMPARE(m_asked, 2);
    }

    // ------------------------------------------------------------------------------------- Phase 13 (rc2 review)

    // 1.1: while a 0600 file is replaced, its new content is never readable by another account: not while the upload
    // is paused half-way, and not in the temporary a cut connection leaves behind.
    void uploadTemporaryIsNeverReadableByOthers() {
        QVERIFY(putRemote(QStringLiteral("secret.conf"), "password=old\n", QStringLiteral("600")));
        QVERIFY(openBrowser());
        QString local;
        QVERIFY(openForEdit(QStringLiteral("secret.conf"), local));
        QVERIFY(m_srv.execDetached(probeScript(QStringLiteral("secret.conf"), QStringLiteral("STOP"), QStringLiteral("/tmp/probe-stop.txt")), true));
        QTest::qWait(500);
        QSignalSpy uploaded(editor(), &st::ui::RemoteEditManager::uploaded);
        QByteArray sum;
        QVERIFY(saveLarge(local, 64, 'p', &sum));
        QVERIFY(uploaded.wait(180000));
        QCOMPARE(uploaded.at(0).at(1).toBool(), true);
        QCOMPARE(m_srv.exec(QStringLiteral("cat /tmp/probe-stop.txt"), true).out.trimmed(), QByteArray("600 DENIED"));
        QCOMPARE(m_srv.exec(QStringLiteral("stat -c %a '%1/secret.conf'").arg(kDir)).out.trimmed(), QByteArray("600"));
        QCOMPARE(m_srv.exec(QStringLiteral("sha256sum '%1/secret.conf'").arg(kDir)).out.left(64), sum);
        QCOMPARE(remoteListing().filter(QStringLiteral(".stpart")).size(), 0);

        // A new file keeps the behaviour it always had (0644 under the server's umask 022).
        const QString fresh = m_dir.filePath(QStringLiteral("fresh.txt"));
        QVERIFY(writeLocal(fresh, "new\n"));
        QVERIFY(m_c->connection(m_id)->upload(fresh, *SftpPath::parse((kDir + QStringLiteral("/fresh.txt")).toStdString()), false,
                                              st::sftp::ConflictPolicy::Fail) != 0);
        QTRY_COMPARE_WITH_TIMEOUT(m_srv.exec(QStringLiteral("stat -c %a '%1/fresh.txt' 2>/dev/null").arg(kDir)).out.trimmed(), QByteArray("644"), 30000);
        (void)m_srv.exec(QStringLiteral("rm -f '%1/fresh.txt' '%1/secret.conf'").arg(kDir));
    }

    void cutConnectionLeavesNoReadableTemporary() {
        QVERIFY(putRemote(QStringLiteral("keys.txt"), "k=old\n", QStringLiteral("600")));
        QVERIFY(openBrowser());
        QString local;
        QVERIFY(openForEdit(QStringLiteral("keys.txt"), local));
        QVERIFY(m_srv.execDetached(probeScript(QStringLiteral("keys.txt"), QStringLiteral("KILL"), QStringLiteral("/tmp/probe-kill.txt")), true));
        QTest::qWait(500);
        QSignalSpy uploaded(editor(), &st::ui::RemoteEditManager::uploaded);
        QByteArray sum;
        QVERIFY(saveLarge(local, 64, 'k', &sum));
        QVERIFY(uploaded.wait(120000));
        QCOMPARE(uploaded.at(0).at(1).toBool(), false);  // cut half-way
        // The probe looked at the leftover right after it killed the connection.
        QCOMPARE(m_srv.exec(QStringLiteral("cat /tmp/probe-kill.txt"), true).out.trimmed(), QByteArray("600 DENIED"));
        // The browser reconnects and uploads again; the file keeps its mode, no temporary stays.
        QTRY_COMPARE_WITH_TIMEOUT(uploaded.size(), 2, 120000);
        QCOMPARE(uploaded.at(1).at(1).toBool(), true);
        QCOMPARE(m_srv.exec(QStringLiteral("stat -c %a '%1/keys.txt'").arg(kDir)).out.trimmed(), QByteArray("600"));
        QCOMPARE(m_srv.exec(QStringLiteral("sha256sum '%1/keys.txt'").arg(kDir)).out.left(64), sum);
        QTRY_COMPARE_WITH_TIMEOUT(remoteListing().filter(QStringLiteral(".stpart")).size(), 0, 15000);
        (void)m_srv.exec(QStringLiteral("rm -f '%1/keys.txt'").arg(kDir));
    }

    // Phase 14 (2.2): the server refuses to restore the edited file's permission bits: the status message says so.
    void refusedPermissionBitsAreInTheStatusMessage() {
        const auto refuse = [this](bool on) {
            return m_srv.exec(QStringLiteral("sed -i 's/^Subsystem sftp .*/Subsystem sftp internal-sftp%1/' /etc/ssh/sshd_config && kill -HUP 1 && sleep 1")
                                  .arg(on ? QStringLiteral(" -P setstat,fsetstat") : QString()), true).ok();
        };
        QVERIFY(putRemote(QStringLiteral("shared.txt"), "one\n", QStringLiteral("664")));
        QVERIFY(refuse(true));
        const bool opened = openBrowser();
        QString local;
        const bool editing = opened && openForEdit(QStringLiteral("shared.txt"), local);
        QStringList texts;
        bool uploadedOk = false;
        if (editing) {
            connect(editor(), &st::ui::RemoteEditManager::message, this, [&](const QString& t) { texts << t; });
            QSignalSpy uploaded(editor(), &st::ui::RemoteEditManager::uploaded);
            uploadedOk = writeLocal(local, "two\n") && uploaded.wait(30000) && uploaded.at(0).at(1).toBool();
            QTest::qWait(300);
        }
        closeBrowser();
        QVERIFY(refuse(false));
        QVERIFY(editing);
        QVERIFY(uploadedOk);
        QCOMPARE(*remote(QStringLiteral("shared.txt")), QByteArray("two\n"));
        QCOMPARE(m_srv.exec(QStringLiteral("stat -c %a '%1/shared.txt'").arg(kDir)).out.trimmed(), QByteArray("600"));
        QVERIFY2(!texts.filter(QStringLiteral("permissions")).isEmpty(), qPrintable(texts.join(QStringLiteral(" | "))));
    }

    // 1.2: changes that were not uploaded survive the application's shutdown and the stale-folder clean-up of the
    // next start.
    void shutdownKeepsChangesThatWereNotUploaded() {
        QVERIFY(putRemote(QStringLiteral("draft.txt"), "v1\n"));
        QVERIFY(openBrowser());
        QString local;
        QVERIFY(openForEdit(QStringLiteral("draft.txt"), local));
        QTest::qWait(1100);
        QVERIFY(putRemote(QStringLiteral("draft.txt"), "v1 theirs\n"));
        m_answer = RemoteChangedChoice::KeepRemote;  // not uploaded: the local copy now differs from the server
        QVERIFY(writeLocal(local, "v2 mine\n"));
        QTRY_COMPARE_WITH_TIMEOUT(m_asked, 1, 30000);
        QTest::qWait(500);
        const QString folder = editor()->folder();
        m_c->shutdown();  // what closing the application does once the user was asked (or never could be)
        m_c.reset();
        const bool kept = QFileInfo::exists(local);
        const auto contents = [&] {
            QFile f(local);
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        };
        QVERIFY2(kept, "the edited file was deleted with the browser");
        QCOMPARE(contents(), QByteArray("v2 mine\n"));
        (void)st::ui::RemoteEditManager::removeStaleFolders();  // the next start
        QVERIFY2(QFileInfo::exists(local), "the next start deleted the edited file");
        QCOMPARE(contents(), QByteArray("v2 mine\n"));
        QDir(folder).removeRecursively();
    }

    // 1.3: the "remote file changed" question can outlive the browser, its connection and the edited item.
    void remoteChangedQuestionSurvivesTheBrowserClosing() {
        QVERIFY(putRemote(QStringLiteral("q1.txt"), "base\n"));
        QVERIFY(openBrowser());
        QString local;
        QVERIFY(openForEdit(QStringLiteral("q1.txt"), local));
        QTest::qWait(1100);
        QVERIFY(putRemote(QStringLiteral("q1.txt"), "theirs\n"));
        const QString folder = editor()->folder();
        editor()->hooks().remoteChanged = [this](const QString&) {
            ++m_asked;
            TestRemoteEditDocker* self = this;  // the hook itself belongs to the editor that is destroyed now
            self->m_c->shutdown();
            return RemoteChangedChoice::Overwrite;
        };
        QVERIFY(writeLocal(local, "mine\n"));
        QTRY_COMPARE_WITH_TIMEOUT(m_asked, 1, 30000);
        QTest::qWait(1500);
        QCOMPARE(*remote(QStringLiteral("q1.txt")), QByteArray("theirs\n"));  // nothing was sent after the browser went
        m_c.reset();
        QDir(folder).removeRecursively();
    }

    void remoteChangedQuestionSurvivesTheConnectionEnding() {
        QVERIFY(putRemote(QStringLiteral("q2.txt"), "base\n"));
        QVERIFY(openBrowser());
        QString local;
        QVERIFY(openForEdit(QStringLiteral("q2.txt"), local));
        QTest::qWait(1100);
        QVERIFY(putRemote(QStringLiteral("q2.txt"), "theirs 1\n"));
        int calls = 0;
        editor()->hooks().remoteChanged = [this, &calls](const QString&) {
            ++m_asked;
            if (++calls == 1) {
                // While the question is open the connection ends and comes back, and the file changes once more.
                if (!dropConnections(m_srv)) return RemoteChangedChoice::KeepRemote;
                (void)QTest::qWaitFor([&] { return !browser()->isReady(); }, 30000);
                (void)QTest::qWaitFor([&] { return browser()->isReady(); }, 60000);
                QTest::qWait(1100);
                (void)putRemote(QStringLiteral("q2.txt"), "theirs 2\n");
            }
            return RemoteChangedChoice::Overwrite;
        };
        QSignalSpy uploaded(editor(), &st::ui::RemoteEditManager::uploaded);
        QVERIFY(writeLocal(local, "mine\n"));
        QTRY_VERIFY_WITH_TIMEOUT(!uploaded.isEmpty(), 120000);
        QTest::qWait(1000);
        // The answer was about "theirs 1"; the server now holds another version, which is asked about again.
        QCOMPARE(m_asked, 2);
        QCOMPARE(uploaded.size(), 1);
        QCOMPARE(*remote(QStringLiteral("q2.txt")), QByteArray("mine\n"));
    }

    // 1.3 with the API rc3 added: the edited file is dropped (Discard) while the question is open.
    void remoteChangedQuestionSurvivesTheFileBeingDropped() {
        QString local;
        QVERIFY(makeUnsaved(QStringLiteral("q3.txt"), local, false));
        editor()->hooks().remoteChanged = [this](const QString& path) {
            ++m_asked;
            (void)editor()->stopEditing(*SftpPath::parse(path.toStdString()), true);
            return RemoteChangedChoice::Overwrite;
        };
        QSignalSpy uploaded(editor(), &st::ui::RemoteEditManager::uploaded);
        QVERIFY(writeLocal(local, "mine\n"));
        QTRY_COMPARE_WITH_TIMEOUT(m_asked, 1, 30000);
        QTest::qWait(1500);
        QCOMPARE(uploaded.size(), 0);
        QCOMPARE(editor()->count(), 0);
        QVERIFY(!QFileInfo::exists(local));
        QCOMPARE(*remote(QStringLiteral("q3.txt")), QByteArray("theirs\n"));
    }

    // 1.2: closing a browser with changes that were not uploaded asks; every answer does what it says.
    void closeAsksCancelKeepsTheBrowser() {
        QString local;
        QVERIFY(makeUnsaved(QStringLiteral("c1.txt"), local));
        QList<st::ui::UnsavedEdit> asked;
        m_c->setUnsavedEditsPrompt([&](const QList<st::ui::UnsavedEdit>& files, const QString&, st::ui::UnsavedEditsAnswerFn answer) {
            asked = files;
            answer({st::ui::UnsavedEditsChoice::Cancel, {}});
        });
        m_c->requestClose(m_id);
        QCOMPARE(asked.size(), 1);
        QCOMPARE(asked[0].remotePath, kDir + QStringLiteral("/c1.txt"));
        QCOMPARE(asked[0].server, QStringLiteral("edit"));
        QVERIFY(m_c->browser(m_id) != nullptr);  // still open
        QVERIFY(QFileInfo::exists(local));
        QVERIFY(!m_c->isAskingAboutUnsaved());
    }

    void closeAsksSaveCopiesThenCloses() {
        QString local;
        QVERIFY(makeUnsaved(QStringLiteral("c2.txt"), local));
        const QString folder = editor()->folder();
        QTemporaryDir out;
        QVERIFY(writeLocal(out.filePath(QStringLiteral("c2.txt")), "already here\n"));  // never replaced
        m_c->setUnsavedEditsPrompt([&](const QList<st::ui::UnsavedEdit>&, const QString&, st::ui::UnsavedEditsAnswerFn answer) {
            answer({st::ui::UnsavedEditsChoice::SaveCopies, out.path()});
        });
        m_c->requestClose(m_id);
        QTRY_VERIFY_WITH_TIMEOUT(m_c->browser(m_id) == nullptr, 10000);
        QFile copy(out.filePath(QStringLiteral("c2 (2).txt")));
        QVERIFY(copy.open(QIODevice::ReadOnly));
        QCOMPARE(copy.readAll(), QByteArray("mine\n"));
        QFile kept(out.filePath(QStringLiteral("c2.txt")));
        QVERIFY(kept.open(QIODevice::ReadOnly));
        QCOMPARE(kept.readAll(), QByteArray("already here\n"));
        QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(folder), 10000);  // saved elsewhere: nothing left to recover
        QCOMPARE(*remote(QStringLiteral("c2.txt")), QByteArray("theirs\n"));
    }

    void closeAsksDiscardThenCloses() {
        QString local;
        QVERIFY(makeUnsaved(QStringLiteral("c3.txt"), local));
        const QString folder = editor()->folder();
        m_c->setUnsavedEditsPrompt([&](const QList<st::ui::UnsavedEdit>&, const QString&, st::ui::UnsavedEditsAnswerFn answer) {
            answer({st::ui::UnsavedEditsChoice::Discard, {}});
        });
        m_c->requestClose(m_id);
        QTRY_VERIFY_WITH_TIMEOUT(m_c->browser(m_id) == nullptr, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(folder), 10000);
        QCOMPARE(*remote(QStringLiteral("c3.txt")), QByteArray("theirs\n"));
    }

    void closeAsksUploadThenCloses() {
        QString local;
        QVERIFY(makeUnsaved(QStringLiteral("c4.txt"), local));
        const QString folder = editor()->folder();
        int prompts = 0;
        m_c->setUnsavedEditsPrompt([&](const QList<st::ui::UnsavedEdit>&, const QString&, st::ui::UnsavedEditsAnswerFn answer) {
            ++prompts;
            // Answered later, after the prompt returned (as the real box does).
            QTimer::singleShot(50, [answer] { answer({st::ui::UnsavedEditsChoice::Upload, {}}); });
        });
        m_answer = RemoteChangedChoice::Overwrite;  // the server's version changed: the usual question still comes
        bool proceeded = false;
        QVERIFY(m_c->requestCloseAll([&] { proceeded = true; }));
        QTRY_VERIFY_WITH_TIMEOUT(proceeded, 60000);
        QCOMPARE(prompts, 1);
        QCOMPARE(m_asked, 2);  // once when the save was kept back, once for the upload at close
        QCOMPARE(*remote(QStringLiteral("c4.txt")), QByteArray("mine\n"));
        QVERIFY(editor()->unsavedEdits().isEmpty());
        closeBrowser();
        QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(folder), 10000);
    }

    void closeAsksAgainWhenTheConnectionIsDown() {
        QString local;
        QVERIFY(makeUnsaved(QStringLiteral("c5.txt"), local));
        // The server goes away: connections are cut and the container is paused, so reconnecting cannot succeed.
        QVERIFY(dropConnections(m_srv));
        QVERIFY(m_srv.pause());
        QTRY_VERIFY_WITH_TIMEOUT(!browser()->isReady(), 30000);
        QStringList problems;
        m_c->setUnsavedEditsPrompt([&](const QList<st::ui::UnsavedEdit>&, const QString& problem, st::ui::UnsavedEditsAnswerFn answer) {
            problems << problem;
            answer({problems.size() == 1 ? st::ui::UnsavedEditsChoice::Upload : st::ui::UnsavedEditsChoice::SaveCopies, m_dir.path()});
        });
        bool proceeded = false;
        QVERIFY(m_c->requestCloseAll([&] { proceeded = true; }));
        QTRY_VERIFY_WITH_TIMEOUT(proceeded, 30000);
        QVERIFY(m_srv.unpause());
        QCOMPARE(problems.size(), 2);
        QVERIFY(problems[0].isEmpty());
        QVERIFY2(problems[1].contains(QStringLiteral("connection")), qPrintable(problems[1]));
        QFile copy(m_dir.filePath(QStringLiteral("c5.txt")));
        QVERIFY(copy.open(QIODevice::ReadOnly));
        QCOMPARE(copy.readAll(), QByteArray("mine\n"));
    }

    // 1.2: closing the application goes through the same question (MainWindow::closeEvent).
    void applicationCloseAsksFirst() {
        st::app::Settings settings(m_dir.filePath(QStringLiteral("window.ini")));
        m_window = std::make_unique<st::ui::MainWindow>(settings);
        m_window->setSessionManager(m_manager.get());
        m_window->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_window.get()));
        QString local;
        QVERIFY(makeUnsaved(QStringLiteral("w1.txt"), local));
        int prompts = 0;
        st::ui::UnsavedEditsChoice next = st::ui::UnsavedEditsChoice::Cancel;
        m_window->sftp().setUnsavedEditsPrompt([&](const QList<st::ui::UnsavedEdit>& files, const QString&, st::ui::UnsavedEditsAnswerFn answer) {
            ++prompts;
            QCOMPARE(files.size(), 1);
            answer({next, {}});
        });
        // Cancel: the window stays.
        QVERIFY(!m_window->close());
        QCOMPARE(prompts, 1);
        QVERIFY(m_window->isVisible());
        QVERIFY(QFileInfo::exists(local));
        // Discard: the window closes and the copy is gone.
        next = st::ui::UnsavedEditsChoice::Discard;
        (void)m_window->close();
        QTRY_VERIFY_WITH_TIMEOUT(!m_window->isVisible(), 10000);
        QCOMPARE(prompts, 2);
        QTRY_VERIFY_WITH_TIMEOUT(!QFileInfo::exists(local), 10000);
        m_window.reset();
    }

    // 1.2: after a crash or kill the lock file is gone (it is deleted when its handle closes); the manifest tells the
    // next start which files differ from what was uploaded. A killed run is simulated by copying a live folder.
    void recoveredAfterAKill() {
        QString local;
        QVERIFY(makeUnsaved(QStringLiteral("k1.txt"), local));
        const QString folder = editor()->folder();
        const QString dead = QFileInfo(folder).absolutePath() + QStringLiteral("/SecureTerminal-edit-killed%1").arg(QCoreApplication::applicationPid());
        QVERIFY(QDir().mkpath(dead));
        for (const QFileInfo& e : QDir(folder).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot)) {
            if (e.fileName() == QStringLiteral("in-use.lock")) continue;  // held by the live process; gone after a kill
            if (e.isDir()) {
                QVERIFY(QDir().mkpath(dead + QLatin1Char('/') + e.fileName()));
                for (const QFileInfo& f : QDir(e.absoluteFilePath()).entryInfoList(QDir::Files))
                    QVERIFY(QFile::copy(f.absoluteFilePath(), dead + QLatin1Char('/') + e.fileName() + QLatin1Char('/') + f.fileName()));
            } else {
                QVERIFY(QFile::copy(e.absoluteFilePath(), dead + QLatin1Char('/') + e.fileName()));
            }
        }
        // The manifest holds the remote path and the base hash, nothing secret.
        QFile manifest(dead + QStringLiteral("/edits.json"));
        QVERIFY(manifest.open(QIODevice::ReadOnly));
        const QByteArray text = manifest.readAll();
        manifest.close();
        QVERIFY(text.contains("/home/tester/edit/k1.txt"));
        QVERIFY(!text.contains("PRIVATE KEY") && !text.contains(m_key->privatePath.toUtf8()));
        QCOMPARE(st::ui::RemoteEditManager::removeStaleFolders(), 0);  // the live folder is in use, the dead one unsaved
        QVERIFY(QFileInfo::exists(dead));
        QList<st::ui::UnsavedEdit> found;
        for (const auto& e : st::ui::RemoteEditManager::recoverableEdits()) {
            if (e.localPath.startsWith(dead)) found << e;
        }
        QCOMPARE(found.size(), 1);
        QCOMPARE(found[0].remotePath, kDir + QStringLiteral("/k1.txt"));
        QCOMPARE(found[0].server, QStringLiteral("edit"));
        QVERIFY(found[0].baseKnown);
        st::ui::RemoteEditManager::discardRecovered(found);
        QVERIFY(!QFileInfo::exists(dead));
        QVERIFY(QFileInfo::exists(local));  // the live folder is untouched
    }

    void connectionLostDuringUploadKeepsTheRemoteFileAndRetries() {
        // Large enough that the upload is still running when the connection is cut.
        QVERIFY(putRemote(QStringLiteral("big.log"), QByteArray("small original\n")));
        QVERIFY(openBrowser());
        QString local;
        QVERIFY(openForEdit(QStringLiteral("big.log"), local));
        const QByteArray before = *remote(QStringLiteral("big.log"));
        // 192 MiB: the upload must still be running when `docker exec pkill` (a few hundred ms) lands.
        QCryptographicHash expected(QCryptographicHash::Sha256);
        QSignalSpy uploaded(editor(), &st::ui::RemoteEditManager::uploaded);
        {
            // Written under another name and renamed into place (as editors save), so no half-written version is
            // picked up by the save detection.
            QFile f(local + QStringLiteral(".new~"));
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
            for (int i = 0; i < 192; ++i) {
                const QByteArray block(1024 * 1024, static_cast<char>('a' + i % 26));
                QCOMPARE(f.write(block), block.size());
                expected.addData(block);
            }
        }
        QVERIFY(QFile::remove(local));
        QVERIFY(QFile::rename(local + QStringLiteral(".new~"), local));
        // Cut every connection of the test user while the upload runs.
        bool cut = false;
        QElapsedTimer t;
        t.start();
        while (!cut && t.elapsed() < 60000) {
            const auto* model = browser()->transferModel();
            for (int r = 0; r < model->rowCount(); ++r) {
                const auto* p = model->find(model->idAt(r));
                if (p != nullptr && p->direction == st::sftp::TransferDirection::Upload && p->state == st::sftp::TransferState::Running &&
                    p->bytesDone > 4 * 1024 * 1024) {
                    QVERIFY(dropConnections(m_srv));
                    cut = true;
                    break;
                }
            }
            QTest::qWait(5);
        }
        QVERIFY2(cut, "the upload was not seen running");
        if (uploaded.isEmpty()) QVERIFY(uploaded.wait(30000));  // may already have arrived during the polling above
        QCOMPARE(uploaded.at(0).at(1).toBool(), false);
        // The file on the server is untouched (the new data went to a temporary name, never renamed).
        QCOMPARE(*remote(QStringLiteral("big.log")), before);
        // The browser reconnects by itself; the pending upload is checked and sent again.
        QTRY_COMPARE_WITH_TIMEOUT(uploaded.size(), 2, 120000);
        QCOMPARE(uploaded.at(1).at(1).toBool(), true);
        const QByteArray remoteSum = m_srv.exec(QStringLiteral("sha256sum '%1/big.log'").arg(kDir)).out.left(64);
        QCOMPARE(remoteSum, expected.result().toHex());
        QCOMPARE(m_asked, 0);  // the remote file had not changed: no question
        QTRY_COMPARE_WITH_TIMEOUT(remoteListing().filter(QStringLiteral(".stpart")).size(), 0, 15000);  // the interrupted temporary was removed
        QCOMPARE(editor()->pendingUploads(), 0);
    }
};

QTEST_MAIN(TestRemoteEditDocker)
#include "test_remote_edit_docker.moc"
