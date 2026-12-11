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

    st::ui::SftpBrowser* browser() const { return m_c->browser(m_id); }
    st::ui::RemoteEditManager* editor() const { return browser()->remoteEditor(); }

    bool openBrowser() {
        m_c = std::make_unique<st::ui::SftpController>();
        m_c->setSessionManager(m_manager.get());
        st::ssh::ReconnectSettings timing;
        timing.initialDelay = 300ms;
        timing.maxDelay = 2000ms;
        timing.jitter = 0.0;
        m_c->setReconnectTiming(timing);
        const auto id = m_c->openForSaved(QString::fromStdString(m_sessionId));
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
        if (m_c) {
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
    void cleanup() { closeBrowser(); }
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
