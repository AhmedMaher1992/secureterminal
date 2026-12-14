// Phase 9 part 5: interrupted SFTP transfers continue from the verified offset after the browser reconnects. The
// connection is killed on the server (OpenSSH in Docker) while a large upload or download is running; the result is
// compared by sha256 on both sides. A changed source or a damaged partial makes the transfer restart instead.
// Skips (visibly) without Docker.
#include <QCryptographicHash>
#include <QDirIterator>
#include <QtTest>
#include <filesystem>

#include "security/InMemoryCredentialStore.h"
#include "sessions/SessionManager.h"
#include "sftp/SftpConnection.h"
#include "sftp/SftpTransferModel.h"
#include "sftp_fixture.h"
#include "ssh_fixture.h"
#include "ui/ReconnectScheduler.h"
#include "ui/SftpBrowser.h"
#include "ui/SftpController.h"

using namespace sshtest;
using namespace std::chrono_literals;
using st::sftp::SftpPath;
using st::sftp::TransferProgress;
using st::sftp::TransferState;

namespace {
QByteArray sha256File(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash h(QCryptographicHash::Sha256);
    h.addData(&f);
    return h.result().toHex();
}
bool dropConnections(const DockerSshd& c) { return c.exec("pkill -f 'sshd: teste[r]'; true", true).ok(); }
}  // namespace

class TestSftpResumeDocker : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    std::optional<KeyPair> m_key;
    DockerSshd m_srv;
    std::unique_ptr<st::sessions::SessionManager> m_manager;
    std::string m_sessionId;

    std::unique_ptr<st::ui::SftpController> open(st::ui::SftpController::Id& id, std::chrono::milliseconds firstDelay = 500ms) {
        auto c = std::make_unique<st::ui::SftpController>();
        c->setSessionManager(m_manager.get());
        st::ssh::ReconnectSettings timing;
        timing.initialDelay = firstDelay;
        timing.maxDelay = 3000ms;
        timing.jitter = 0.0;
        c->setReconnectTiming(timing);
        const auto opened = c->openForSaved(QString::fromStdString(m_sessionId));
        if (!opened) return nullptr;
        id = *opened;
        return c;
    }
    // Waits for a transfer through browser `b` to pass `fraction` and kills the connection; returns the bytes done.
    std::uint64_t interruptAt(st::ui::SftpController& c, st::ui::SftpController::Id id, double fraction) {
        std::uint64_t at = 0;
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < 60000) {
            const auto* model = c.browser(id)->transferModel();
            for (int r = 0; r < model->rowCount(); ++r) {
                const TransferProgress* p = model->find(model->idAt(r));
                if (p != nullptr && p->state == TransferState::Running && p->bytesTotal > 0 &&
                    p->bytesDone > static_cast<std::uint64_t>(fraction * static_cast<double>(p->bytesTotal))) {
                    at = p->bytesDone;
                    (void)dropConnections(m_srv);
                    return at;
                }
            }
            QTest::qWait(5);
        }
        return 0;
    }
    // Directory transfers: kills the connection once `bytes` have been copied (a download tree has no known total).
    std::uint64_t interruptAfter(st::ui::SftpController& c, st::ui::SftpController::Id id, std::uint64_t bytes) {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < 120000) {
            const auto* model = c.browser(id)->transferModel();
            for (int r = 0; r < model->rowCount(); ++r) {
                const TransferProgress* p = model->find(model->idAt(r));
                if (p != nullptr && p->state == TransferState::Running && p->bytesDone > bytes) {
                    const std::uint64_t at = p->bytesDone;
                    (void)dropConnections(m_srv);
                    return at;
                }
            }
            QTest::qWait(5);
        }
        return 0;
    }
    // ---- Phase 14: permissions of resumed uploads
    static constexpr const char* kShare = "/home/tester/share";
    QByteArray mode(const QString& path) const { return m_srv.exec("stat -c %a '" + path + "' 2>/dev/null").out.trimmed(); }
    // sshd answers every request to change permissions or times with "permission denied" (or allows them again). New
    // connections use it; -P is OpenSSH's own option for refusing sftp requests.
    bool refuseSetstat(bool refuse) const {
        return m_srv.exec(QString("sed -i 's/^Subsystem sftp .*/Subsystem sftp internal-sftp%1/' /etc/ssh/sshd_config && kill -HUP 1 && sleep 1")
                              .arg(refuse ? " -P setstat,fsetstat" : ""), true).ok();
    }
    // A root loop in the container: while /tmp/watch exists it records "<mode> <size>" of every upload temporary in
    // kShare, and the account `nobody` tries to read every file there (the names that could be read are recorded).
    bool startWatch() const {
        return m_srv.exec("rm -f /tmp/modes /tmp/readable; touch /tmp/watch /tmp/modes; chmod 666 /tmp/modes; chmod 644 /tmp/watch", true).ok() &&
               m_srv.execDetached(QString("cd %1; while [ -e /tmp/watch ]; do for f in .*.stpart; do [ -e \"$f\" ] && stat -c '%a %s' \"$f\" >> /tmp/modes 2>/dev/null; done; usleep 2000; done").arg(kShare), true) &&
               m_srv.execDetached(QString("su -s /bin/sh nobody -c 'cd %1; while [ -e /tmp/watch ]; do for f in * .*.stpart; do [ -f \"$f\" ] && head -c 1 \"$f\" >/dev/null 2>&1 && echo \"$f\"; done; usleep 2000; done' > /tmp/readable").arg(kShare), true);
    }
    void stopWatch() const { (void)m_srv.exec("rm -f /tmp/watch; sleep 0.3", true); }
    QByteArrayList readableNames() const { return m_srv.exec("sort -u /tmp/readable", true).out.trimmed().split('\n'); }
    bool writeBig(const QString& local, int mib, quint64 seed) const {
        QFile f(local);
        if (!f.open(QIODevice::WriteOnly)) return false;
        for (int i = 0; i < mib; ++i) f.write(sftptest::pseudoRandom(1 << 20, seed + static_cast<quint64>(i)));
        return true;
    }
    // Uploads `local` to kShare/name (Overwrite), cuts the connection, calls `whileCut` before the retry, and returns
    // the finished transfer (nullopt with a warning when something went wrong on the way).
    std::optional<TransferProgress> cutUpload(const QString& local, const QString& name, const std::function<bool()>& whileCut) {
        st::ui::SftpController::Id id = 0;
        auto c = open(id, 5000ms);  // a slow first retry leaves time to look at (and change) the server
        if (!c || !QTest::qWaitFor([&] { return c->browser(id)->isReady(); }, 30000)) return std::nullopt;
        if (c->connection(id)->upload(local, *SftpPath::parse((QString(kShare) + "/" + name).toStdString()), false, st::sftp::ConflictPolicy::Overwrite) == 0) return std::nullopt;
        std::optional<TransferProgress> result;
        if (interruptAt(*c, id, 0.3) > 0 && QTest::qWaitFor([&] { return c->browser(id)->pendingResumes() == 1; }, 20000) && whileCut() &&
            QTest::qWaitFor([&] { return completed(*c, id) != nullptr; }, 120000)) {
            result = *completed(*c, id);
        }
        c->shutdown();
        return result;
    }

    static const TransferProgress* completed(st::ui::SftpController& c, st::ui::SftpController::Id id) {
        const auto* model = c.browser(id)->transferModel();
        for (int r = 0; r < model->rowCount(); ++r) {
            const TransferProgress* p = model->find(model->idAt(r));
            // A row that failed with resume information is about to be continued: not finished yet.
            if (p != nullptr && (p->state == TransferState::Completed || (p->state == TransferState::Failed && !p->resume))) return p;
        }
        return nullptr;
    }

private slots:
    void initTestCase() {
        QString why;
        if (!DockerSshd::available(&why)) QSKIP(qPrintable("Docker SFTP resume tests need Docker: " + why));
        QVERIFY(m_dir.isValid());
        m_key = generateKey(m_dir.path(), "resume_ed25519", "ed25519");
        QVERIFY(m_key);
        QVERIFY(m_srv.start(*m_key));
        QVERIFY(m_srv.exec(QString("mkdir -p %1 && chmod 755 %1 /home/tester").arg(kShare)).ok());
        auto opened = st::sessions::SessionManager::open(std::filesystem::path(m_dir.path().toStdWString()) / L"r.db",
                                                         std::make_shared<st::security::InMemoryCredentialStore>());
        QVERIFY(opened.ok());
        m_manager = std::move(opened).value();
        st::sessions::SavedSession s;
        s.name = "resume";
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
    void cleanupTestCase() {
        m_srv.stop();
        m_manager.reset();
    }

    void interruptedUploadContinuesFromTheVerifiedOffset() {
        const QString local = m_dir.filePath("up.bin");
        {
            QFile f(local);
            QVERIFY(f.open(QIODevice::WriteOnly));
            for (int i = 0; i < 96; ++i) f.write(sftptest::pseudoRandom(1 << 20, static_cast<quint64>(i + 1)));
        }
        st::ui::SftpController::Id id = 0;
        auto c = open(id);
        QVERIFY(c);
        QTRY_VERIFY_WITH_TIMEOUT(c->browser(id)->isReady(), 30000);
        QVERIFY(c->connection(id)->upload(local, *SftpPath::parse("/home/tester/up.bin"), false, st::sftp::ConflictPolicy::Fail) != 0);
        const std::uint64_t at = interruptAt(*c, id, 0.25);
        QVERIFY2(at > 0, "the upload finished before it could be interrupted");
        QTRY_VERIFY_WITH_TIMEOUT(c->browser(id)->pendingResumes() > 0 || (completed(*c, id) && completed(*c, id)->resumedFrom > 0), 30000);
        QTRY_VERIFY_WITH_TIMEOUT(completed(*c, id) != nullptr, 120000);
        const TransferProgress* p = completed(*c, id);
        QVERIFY2(p->state == TransferState::Completed, qPrintable(st::sftp::SftpTransferModel::describe(*p)));
        QVERIFY2(p->resumedFrom > 0 && !p->restarted, qPrintable(st::sftp::SftpTransferModel::describe(*p)));
        qInfo() << "upload interrupted at" << at / 1024 << "KiB, resumed at" << p->resumedFrom / 1024 << "KiB of" << p->bytesTotal / 1024;
        const QByteArray remoteHash = m_srv.exec("sha256sum /home/tester/up.bin | cut -d' ' -f1").out.trimmed();
        QCOMPARE(remoteHash, sha256File(local));
        QVERIFY(!m_srv.exec("ls -a /home/tester").out.contains(".stpart"));  // no temporary left behind
        c->shutdown();
    }

    void interruptedDownloadContinuesFromTheVerifiedOffset() {
        QVERIFY(m_srv.exec("head -c 100000000 /dev/urandom > /home/tester/down.bin").ok());
        const QByteArray remoteHash = m_srv.exec("sha256sum /home/tester/down.bin | cut -d' ' -f1").out.trimmed();
        const QString local = m_dir.filePath("down.bin");
        st::ui::SftpController::Id id = 0;
        auto c = open(id);
        QVERIFY(c);
        QTRY_VERIFY_WITH_TIMEOUT(c->browser(id)->isReady(), 30000);
        QVERIFY(c->connection(id)->download(*SftpPath::parse("/home/tester/down.bin"), local, false, st::sftp::ConflictPolicy::Fail) != 0);
        const std::uint64_t at = interruptAt(*c, id, 0.3);
        QVERIFY2(at > 0, "the download finished before it could be interrupted");
        QTRY_VERIFY_WITH_TIMEOUT(completed(*c, id) != nullptr && completed(*c, id)->resumedFrom > 0, 120000);
        const TransferProgress* p = completed(*c, id);
        QVERIFY2(p->state == TransferState::Completed, qPrintable(st::sftp::SftpTransferModel::describe(*p)));
        qInfo() << "download interrupted at" << at / 1024 << "KiB, resumed at" << p->resumedFrom / 1024 << "KiB";
        QCOMPARE(sha256File(local), remoteHash);
        int partials = 0;
        for (const auto& e : std::filesystem::directory_iterator(m_dir.path().toStdWString())) {
            partials += e.path().extension() == ".stpart" ? 1 : 0;
        }
        QCOMPARE(partials, 0);
        c->shutdown();
    }

    void aChangedSourceRestartsInsteadOfResuming() {
        QVERIFY(m_srv.exec("head -c 80000000 /dev/urandom > /home/tester/change.bin").ok());
        const QString local = m_dir.filePath("change.bin");
        st::ui::SftpController::Id id = 0;
        auto c = open(id, 4000ms);  // a slow first retry leaves time to change the file
        QVERIFY(c);
        QTRY_VERIFY_WITH_TIMEOUT(c->browser(id)->isReady(), 30000);
        QVERIFY(c->connection(id)->download(*SftpPath::parse("/home/tester/change.bin"), local, false, st::sftp::ConflictPolicy::Fail) != 0);
        QVERIFY(interruptAt(*c, id, 0.3) > 0);
        QVERIFY(m_srv.exec("sleep 1; printf 'changed' >> /home/tester/change.bin").ok());  // new size and mtime
        const QByteArray newHash = m_srv.exec("sha256sum /home/tester/change.bin | cut -d' ' -f1").out.trimmed();
        QTRY_VERIFY_WITH_TIMEOUT(completed(*c, id) != nullptr && completed(*c, id)->state == TransferState::Completed, 120000);
        const TransferProgress* p = completed(*c, id);
        QVERIFY2(p->restarted && p->resumedFrom == 0, qPrintable(st::sftp::SftpTransferModel::describe(*p)));
        QCOMPARE(sha256File(local), newHash);
        c->shutdown();
    }

    void aDamagedPartialRestarts() {
        QVERIFY(m_srv.exec("head -c 80000000 /dev/urandom > /home/tester/damage.bin").ok());
        const QByteArray remoteHash = m_srv.exec("sha256sum /home/tester/damage.bin | cut -d' ' -f1").out.trimmed();
        const QString local = m_dir.filePath("damage.bin");
        st::ui::SftpController::Id id = 0;
        auto c = open(id, 4000ms);
        QVERIFY(c);
        QTRY_VERIFY_WITH_TIMEOUT(c->browser(id)->isReady(), 30000);
        QVERIFY(c->connection(id)->download(*SftpPath::parse("/home/tester/damage.bin"), local, false, st::sftp::ConflictPolicy::Fail) != 0);
        QVERIFY(interruptAt(*c, id, 0.3) > 0);
        QTRY_VERIFY_WITH_TIMEOUT(c->browser(id)->pendingResumes() == 1, 20000);
        // Flip the last byte of the kept partial before the retry.
        bool flipped = false;
        for (const auto& e : std::filesystem::directory_iterator(m_dir.path().toStdWString())) {
            if (e.path().extension() == ".stpart" && e.path().filename().wstring().find(L"damage") != std::wstring::npos) {
                QFile f(QString::fromStdWString(e.path().wstring()));
                QVERIFY(f.open(QIODevice::ReadWrite));
                f.seek(f.size() - 1);
                char ch = 0;
                f.getChar(&ch);
                f.seek(f.size() - 1);
                f.putChar(static_cast<char>(ch ^ 0x5a));
                flipped = true;
            }
        }
        QVERIFY(flipped);
        QTRY_VERIFY_WITH_TIMEOUT(completed(*c, id) != nullptr && completed(*c, id)->state == TransferState::Completed, 120000);
        QVERIFY2(completed(*c, id)->restarted, qPrintable(st::sftp::SftpTransferModel::describe(*completed(*c, id))));
        QCOMPARE(sha256File(local), remoteHash);
        c->shutdown();
    }

    // Phase 10: a folder upload interrupted mid-way keeps the files it finished (same inode on the server afterwards),
    // continues the file in progress from its verified offset and copies the rest; every file matches by sha256.
    void interruptedDirectoryUploadResumesPerFile() {
        QDir root(m_dir.filePath("uptree"));
        QVERIFY(root.mkpath("a/b"));
        QVERIFY(root.mkpath("c"));
        const QStringList files{"f1.bin", "a/f2.bin", "a/b/f3.bin", "a/b/f4.bin", "c/f5.bin", "c/f6.bin"};
        int seed = 100;
        for (const QString& f : files) {
            QFile out(root.filePath(f));
            QVERIFY(out.open(QIODevice::WriteOnly));
            for (int i = 0; i < 16; ++i) out.write(sftptest::pseudoRandom(1 << 20, static_cast<quint64>(++seed)));
        }
        st::ui::SftpController::Id id = 0;
        auto c = open(id, 4000ms);  // a slow first retry leaves time to look at the server before the resume
        QVERIFY(c);
        QTRY_VERIFY_WITH_TIMEOUT(c->browser(id)->isReady(), 30000);
        QVERIFY(c->connection(id)->upload(root.path(), *SftpPath::parse("/home/tester/uptree"), true, st::sftp::ConflictPolicy::Fail) != 0);
        const std::uint64_t at = interruptAt(*c, id, 0.4);
        QVERIFY2(at > 0, "the upload finished before it could be interrupted");
        QTRY_VERIFY_WITH_TIMEOUT(c->browser(id)->pendingResumes() == 1, 20000);
        // Files finished before the interruption, with their inode numbers.
        QByteArray before = m_srv.exec("cd /home/tester/uptree && find . -type f ! -name '*.stpart' -exec stat -c '%n %i' {} + | sort").out;
        const int finishedBefore = static_cast<int>(before.trimmed().isEmpty() ? 0 : before.trimmed().split('\n').size());
        QVERIFY2(finishedBefore >= 1, before.constData());
        QTRY_VERIFY_WITH_TIMEOUT(completed(*c, id) != nullptr, 180000);
        const TransferProgress* p = completed(*c, id);
        QVERIFY2(p->state == TransferState::Completed, qPrintable(st::sftp::SftpTransferModel::describe(*p)));
        QVERIFY2(p->resumedFrom > 0 && !p->restarted, qPrintable(st::sftp::SftpTransferModel::describe(*p)));
        QCOMPARE(p->filesDone, 6u);
        qInfo() << "folder upload interrupted at" << at / 1024 << "KiB with" << finishedBefore << "files done, resumed at"
                << p->resumedFrom / 1024 << "KiB of" << p->bytesTotal / 1024;
        const QByteArray after = m_srv.exec("cd /home/tester/uptree && find . -type f -exec stat -c '%n %i' {} + | sort").out;
        for (const QByteArray& line : before.trimmed().split('\n')) QVERIFY2(after.contains(line), line.constData());  // not copied again
        for (const QString& f : files) {
            const QByteArray remote = m_srv.exec("sha256sum /home/tester/uptree/" + f + " | cut -d' ' -f1").out.trimmed();
            QCOMPARE(remote, sha256File(root.filePath(f)));
        }
        QVERIFY(!m_srv.exec("find /home/tester/uptree -name '*.stpart'").out.contains(".stpart"));
        c->shutdown();
    }

    void interruptedDirectoryDownloadResumesPerFile() {
        QVERIFY(m_srv.exec("mkdir -p /home/tester/downtree/x/y /home/tester/downtree/z && cd /home/tester/downtree && "
                           "for f in g1 x/g2 x/y/g3 x/y/g4 z/g5 z/g6; do head -c 16000000 /dev/urandom > $f.bin; done").ok());
        const QString local = m_dir.filePath("downtree");
        st::ui::SftpController::Id id = 0;
        auto c = open(id, 4000ms);
        QVERIFY(c);
        QTRY_VERIFY_WITH_TIMEOUT(c->browser(id)->isReady(), 30000);
        QVERIFY(c->connection(id)->download(*SftpPath::parse("/home/tester/downtree"), local, true, st::sftp::ConflictPolicy::Fail) != 0);
        const std::uint64_t at = interruptAfter(*c, id, 40ull * 1000 * 1000);
        QVERIFY2(at > 0, "the download finished before it could be interrupted");
        QTRY_VERIFY_WITH_TIMEOUT(c->browser(id)->pendingResumes() == 1, 20000);
        QMap<QString, QDateTime> born;  // finished files and their creation time (a new copy would be a new file)
        for (QDirIterator it(local, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories); it.hasNext();) {
            const QFileInfo fi(it.next());
            if (!fi.fileName().endsWith(".stpart")) born.insert(fi.filePath(), fi.birthTime());
        }
        QVERIFY(!born.isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(completed(*c, id) != nullptr, 180000);
        const TransferProgress* p = completed(*c, id);
        QVERIFY2(p->state == TransferState::Completed, qPrintable(st::sftp::SftpTransferModel::describe(*p)));
        QVERIFY2(p->resumedFrom > 0 && !p->restarted, qPrintable(st::sftp::SftpTransferModel::describe(*p)));
        QCOMPARE(p->filesDone, 6u);
        qInfo() << "folder download interrupted at" << at / 1024 << "KiB with" << born.size() << "files done, resumed at"
                << p->resumedFrom / 1024 << "KiB";
        for (auto it = born.cbegin(); it != born.cend(); ++it) QCOMPARE(QFileInfo(it.key()).birthTime(), it.value());
        for (const QString f : {"g1", "x/g2", "x/y/g3", "x/y/g4", "z/g5", "z/g6"}) {
            const QByteArray remote = m_srv.exec("sha256sum /home/tester/downtree/" + f + ".bin | cut -d' ' -f1").out.trimmed();
            QCOMPARE(sha256File(QDir(local).filePath(f + ".bin")), remote);
        }
        int partials = 0;
        for (QDirIterator it(local, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories); it.hasNext();) partials += it.next().endsWith(".stpart") ? 1 : 0;
        QCOMPARE(partials, 0);
        c->shutdown();
    }

    // Phase 14 (2.1): a resumed upload ends with the permissions an uninterrupted one has.
    void resumedUploadOfANewFileKeepsTheUsualMode() {
        const QString local = m_dir.filePath("newmode.bin");
        QVERIFY(writeBig(local, 64, 1000));
        // The reference: the same upload without an interruption.
        {
            st::ui::SftpController::Id id = 0;
            auto c = open(id);
            QVERIFY(c);
            QTRY_VERIFY_WITH_TIMEOUT(c->browser(id)->isReady(), 30000);
            QVERIFY(c->connection(id)->upload(local, *SftpPath::parse("/home/tester/share/reference.bin"), false, st::sftp::ConflictPolicy::Overwrite) != 0);
            QTRY_VERIFY_WITH_TIMEOUT(completed(*c, id) != nullptr, 60000);
            c->shutdown();
        }
        const QByteArray usual = mode("/home/tester/share/reference.bin");
        QCOMPARE(usual, QByteArray("644"));
        const auto p = cutUpload(local, "newmode.bin", [&] { return mode("/home/tester/share/newmode.bin").isEmpty(); });
        QVERIFY(p);
        QVERIFY2(p->state == TransferState::Completed && p->resumedFrom > 0 && !p->restarted, qPrintable(st::sftp::SftpTransferModel::describe(*p)));
        QCOMPARE(mode("/home/tester/share/newmode.bin"), usual);
        QCOMPARE(m_srv.exec("sha256sum /home/tester/share/newmode.bin | cut -d' ' -f1").out.trimmed(), sha256File(local));
    }

    void resumedFolderUploadOfNewFilesKeepsTheUsualMode() {
        QDir root(m_dir.filePath("modetree"));
        QVERIFY(root.mkpath("sub"));
        for (int i = 0; i < 4; ++i) QVERIFY(writeBig(root.filePath(i < 2 ? QString("f%1.bin").arg(i) : QString("sub/f%1.bin").arg(i)), 20, 2000u + 100u * static_cast<unsigned>(i)));
        st::ui::SftpController::Id id = 0;
        auto c = open(id, 2000ms);
        QVERIFY(c);
        QTRY_VERIFY_WITH_TIMEOUT(c->browser(id)->isReady(), 30000);
        QVERIFY(c->connection(id)->upload(root.path(), *SftpPath::parse("/home/tester/share/modetree"), true, st::sftp::ConflictPolicy::Fail) != 0);
        QVERIFY(interruptAt(*c, id, 0.4) > 0);
        QTRY_VERIFY_WITH_TIMEOUT(completed(*c, id) != nullptr, 120000);
        const TransferProgress* p = completed(*c, id);
        QVERIFY2(p->state == TransferState::Completed && p->resumedFrom > 0 && !p->restarted, qPrintable(st::sftp::SftpTransferModel::describe(*p)));
        QCOMPARE(m_srv.exec("cd /home/tester/share/modetree && find . -type f -exec stat -c '%a' {} + | sort | uniq -c | tr -s ' '").out.trimmed(), QByteArray("4 644"));
        c->shutdown();
    }

    // 2.1: the replacement of a 0600 file is never readable by another account, interrupted or not, and keeps 0600.
    void resumedReplacementOfAPrivateFileStaysPrivate() {
        const QString local = m_dir.filePath("private.bin");
        QVERIFY(writeBig(local, 64, 3000));
        QVERIFY(m_srv.exec("cd /home/tester/share && rm -rf * && printf old > private.bin && chmod 600 private.bin && printf x > control.txt && chmod 644 control.txt").ok());
        QVERIFY(startWatch());
        const auto p = cutUpload(local, "private.bin", [] { return true; });
        QTest::qWait(300);
        stopWatch();
        QVERIFY(p);
        QVERIFY2(p->state == TransferState::Completed && p->resumedFrom > 0 && !p->restarted, qPrintable(st::sftp::SftpTransferModel::describe(*p)));
        QCOMPARE(readableNames(), QByteArrayList{"control.txt"});  // the watch works, and nothing else could be read
        QCOMPARE(m_srv.exec("cut -d' ' -f1 /tmp/modes | sort -u").out.trimmed(), QByteArray("600"));
        QCOMPARE(mode("/home/tester/share/private.bin"), QByteArray("600"));
        QCOMPARE(m_srv.exec("sha256sum /home/tester/share/private.bin | cut -d' ' -f1").out.trimmed(), sha256File(local));
    }

    // 2.1: the first attempt created a new file (partial 0644); before the retry a 0600 file with that name appeared.
    // Nothing more may go into the partial before it is narrowed.
    void aTargetThatAppearedIsNotExposedByTheResume() {
        const QString local = m_dir.filePath("appeared.bin");
        QVERIFY(writeBig(local, 64, 4000));
        QVERIFY(m_srv.exec("cd /home/tester/share && rm -rf * .*.stpart").ok());
        std::uint64_t cutAt = 0;
        const auto p = cutUpload(local, "appeared.bin", [&] {
            if (m_srv.exec("cd /home/tester/share && stat -c %a .appeared.bin.*.stpart").out.trimmed() != "644") return false;
            cutAt = m_srv.exec("cd /home/tester/share && stat -c %s .appeared.bin.*.stpart").out.trimmed().toULongLong();
            return cutAt > 0 && m_srv.exec("cd /home/tester/share && printf secret > appeared.bin && chmod 600 appeared.bin").ok() && startWatch();
        });
        stopWatch();
        QVERIFY(p);
        QVERIFY2(p->state == TransferState::Completed && p->resumedFrom > 0 && !p->restarted, qPrintable(st::sftp::SftpTransferModel::describe(*p)));
        int grown = 0;
        for (const QByteArray& line : m_srv.exec("sort -u /tmp/modes").out.trimmed().split('\n')) {
            const QByteArrayList f = line.split(' ');
            if (f.size() != 2 || f[1].toULongLong() <= cutAt) continue;
            ++grown;
            QCOMPARE(f[0], QByteArray("600"));
        }
        QVERIFY2(grown > 0, "the watch never saw the partial grow");
        QCOMPARE(mode("/home/tester/share/appeared.bin"), QByteArray("600"));
    }

    void resumedReplacementKeepsTheOldMode() {
        const QString local = m_dir.filePath("script.bin");
        QVERIFY(writeBig(local, 64, 5000));
        QVERIFY(m_srv.exec("cd /home/tester/share && printf old > script.bin && chmod 750 script.bin").ok());
        const auto p = cutUpload(local, "script.bin", [&] { return mode("/home/tester/share/script.bin") == "750"; });
        QVERIFY(p);
        QVERIFY2(p->state == TransferState::Completed && p->resumedFrom > 0 && !p->restarted, qPrintable(st::sftp::SftpTransferModel::describe(*p)));
        QCOMPARE(mode("/home/tester/share/script.bin"), QByteArray("750"));
        QVERIFY(!st::sftp::SftpTransferModel::describe(*p).contains("permissions"));  // nothing to warn about
    }

    // 2.2: a server that refuses to give the replaced file its old permission bits: the user is told.
    void refusedPermissionBitsAreReported() {
        const QString local = m_dir.filePath("refused.txt");
        QVERIFY(sftptest::writeFile(local, "new content\n"));
        QVERIFY(m_srv.exec("cd /home/tester/share && printf old > refused.txt && chmod 644 refused.txt").ok());
        QVERIFY(refuseSetstat(true));
        st::ui::SftpController::Id id = 0;
        auto c = open(id);
        QVERIFY(c);
        const bool ready = QTest::qWaitFor([&] { return c->browser(id)->isReady(); }, 30000);
        const bool started = ready && c->connection(id)->upload(local, *SftpPath::parse("/home/tester/share/refused.txt"), false, st::sftp::ConflictPolicy::Overwrite) != 0;
        const bool done = started && QTest::qWaitFor([&] { return completed(*c, id) != nullptr; }, 30000);
        const QString text = done ? st::sftp::SftpTransferModel::describe(*completed(*c, id)) : QString();
        const bool ok = done && completed(*c, id)->state == TransferState::Completed;
        c->shutdown();
        QVERIFY(refuseSetstat(false));
        QVERIFY2(ok, qPrintable(text));
        QCOMPARE(m_srv.exec("cat /home/tester/share/refused.txt").out, QByteArray("new content\n"));
        QCOMPARE(mode("/home/tester/share/refused.txt"), QByteArray("600"));  // the safe side
        QVERIFY2(text.contains("permissions"), qPrintable(text));
    }

    // 2.1 + 2.2: a partial that cannot be narrowed is not continued: the upload starts again in a 0600 temporary.
    void aPartialThatCannotBeNarrowedIsNotContinued() {
        const QString local = m_dir.filePath("narrow.bin");
        QVERIFY(writeBig(local, 64, 6000));
        QVERIFY(m_srv.exec("cd /home/tester/share && rm -rf * .*.stpart").ok());
        const auto p = cutUpload(local, "narrow.bin", [&] {
            return m_srv.exec("cd /home/tester/share && printf secret > narrow.bin && chmod 600 narrow.bin").ok() && refuseSetstat(true);
        });
        const QByteArray left = m_srv.exec("ls -A /home/tester/share").out.trimmed();
        QVERIFY(refuseSetstat(false));
        QVERIFY(p);
        const QString text = st::sftp::SftpTransferModel::describe(*p);
        QVERIFY2(p->state == TransferState::Completed && p->restarted && p->resumedFrom == 0, qPrintable(text));
        QCOMPARE(mode("/home/tester/share/narrow.bin"), QByteArray("600"));
        QCOMPARE(left, QByteArray("narrow.bin"));
        QCOMPARE(m_srv.exec("sha256sum /home/tester/share/narrow.bin | cut -d' ' -f1").out.trimmed(), sha256File(local));
    }
};

QTEST_MAIN(TestSftpResumeDocker)
#include "test_sftp_resume_docker.moc"
