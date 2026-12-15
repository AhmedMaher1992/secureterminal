// SFTP service integration tests: the real SftpService (own SSH connection, worker thread, libssh blocking SFTP) against the
// asyncssh SFTP test server with deterministic fault injection. No external machine is needed.
#include <QElapsedTimer>
#include <QRegularExpression>

#include "common/Logger.h"
#include "platform/windows/PrivateFile.h"
#include "sftp_fixture.h"

#include <aclapi.h>
#include <sddl.h>

#include <thread>

using namespace sftptest;
using namespace st::sftp;
using sshtest::PyServer;

namespace {
constexpr const char* kPassword = "ZXQ-SFTP-PW-5d21c9-Hunter2";
constexpr const char* kFileSentinel = "ZXQ-FILE-CONTENT-SENTINEL-77f0a3";

std::wstring nativePath(const QString& path) { return QDir::toNativeSeparators(path).toStdWString(); }

// The file's access list as SDDL text ("D:P(A;;FA;;;S-1-5-...)"); "P" marks a list that inherits nothing.
// The "AI" flag is left out: it records how Windows last computed the list and gives nobody any access.
QString accessList(const QString& path) {
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (GetNamedSecurityInfoW(nativePath(path).c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, nullptr, nullptr, &sd) != ERROR_SUCCESS) return {};
    LPWSTR text = nullptr;
    QString out;
    if (ConvertSecurityDescriptorToStringSecurityDescriptorW(sd, SDDL_REVISION_1, DACL_SECURITY_INFORMATION, &text, nullptr)) {
        out = QString::fromWCharArray(text);
        out.replace(QRegularExpression(QStringLiteral("^D:(P?)(AR)?(AI)?")), QStringLiteral("D:\\1"));
        LocalFree(text);
    }
    LocalFree(sd);
    return out;
}
bool setAccessList(const QString& path, const wchar_t* sddl) {
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &sd, nullptr)) return false;
    const bool ok = SetFileSecurityW(nativePath(path).c_str(), DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, sd) != 0;
    LocalFree(sd);
    return ok;
}
QByteArray contents(const QString& path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray("<cannot be read>");
}
}  // namespace

class SftpServiceTest : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    QString m_root, m_slowRoot, m_work;
    PyServer m_main, m_slow;
    QString m_logPath;
    int m_counter = 0;

    std::shared_ptr<ScriptedInteraction> okInteraction() {
        auto i = std::make_shared<ScriptedInteraction>();
        i->hostKey = st::ssh::HostKeyDecision::AcceptOnce;
        i->passwordValue = kPassword;
        return i;
    }
    std::unique_ptr<Rig> connect(PyServer& server, SftpServiceOptions options = {}) {
        auto rig = std::make_unique<Rig>(passwordConfig(server.port()), std::make_shared<st::security::InMemoryHostKeyStore>(), okInteraction(), options);
        return rig;
    }
    // A fresh directory below the server root for one test (relative remote path and local path).
    QString fresh(const QString& base = QString()) {
        const QString root = base.isEmpty() ? m_root : base;
        const QString name = QStringLiteral("t%1").arg(++m_counter);
        QDir().mkpath(root + "/" + name);
        return name;
    }
    static SftpPath rp(const QString& s) { return *SftpPath::parse(s.toStdString()); }
    QString local(const QString& name) { return m_work + "/" + name; }

    static std::string& scratch() { static std::string s; return s; }
    static const char* errText(const std::optional<Listing>& l) {
        scratch() = !l ? std::string("timeout") : l->error.detail + " | " + l->error.message;
        return scratch().c_str();
    }
    static const char* errText(const std::optional<SftpOperationResult>& r) {
        scratch() = !r ? std::string("timeout") : r->error.detail + " | " + r->error.message;
        return scratch().c_str();
    }

    static const SftpFileInfo* find(const Listing& l, const std::string& name) {
        for (const auto& e : l.entries) {
            if (e.name == name) return &e;
        }
        return nullptr;
    }

private slots:
    void initTestCase() {
        qunsetenv("SSH_AUTH_SOCK");
        if (qEnvironmentVariableIsSet("ST_TEST_KEEP_DIR")) {
            m_dir.setAutoRemove(false);  // keep the log and files for diagnostics
            qInfo() << "test directory:" << m_dir.path();
        }
        if (sshtest::pythonWithAsyncssh().isEmpty()) {
            QSKIP("needs python with asyncssh (see docs/ssh/testing.md)");
        }
        m_root = m_dir.filePath("root");
        m_slowRoot = m_dir.filePath("slowroot");
        m_work = m_dir.filePath("work");
        QDir().mkpath(m_root);
        QDir().mkpath(m_slowRoot);
        QDir().mkpath(m_work);
        m_logPath = m_dir.filePath("log/securet.log");
        QDir().mkpath(m_dir.filePath("log"));
        st::log::LoggerOptions lo;
        lo.file = m_logPath.toStdString();
        lo.level = st::log::Level::Trace;
        st::log::logger().start(lo);
        QVERIFY(m_main.start({"--host-key", m_dir.filePath("hostkey"), "--password", kPassword, "--sftp-root", m_root}));
        QVERIFY(m_slow.start({"--host-key", m_dir.filePath("hostkey2"), "--password", kPassword, "--sftp-root", m_slowRoot, "--sftp-delay-ms", "25"}));
    }

    void cleanupTestCase() {
        m_main.stop();
        m_slow.stop();
        st::log::logger().stop();
        QFile log(m_logPath);
        if (log.open(QIODevice::ReadOnly)) {
            const QByteArray text = log.readAll();
            QVERIFY2(text.size() > 2000, "the log should contain the SFTP lifecycle");
            QVERIFY(!text.contains(kPassword));
            QVERIFY(!text.contains(kFileSentinel));
            QVERIFY(!text.contains("PRIVATE KEY"));
            QVERIFY(text.contains("SFTP subsystem ready"));
        }
    }

    // ------------------------------------------------------------------------------- connection

    void connectsAndWalksTheStateMachine() {
        auto rig = connect(m_main);
        QVERIFY(rig->ready());
        QCOMPARE(rig->service->state(), SftpState::Ready);
        const std::vector<SftpState> expected{SftpState::Connecting, SftpState::StartingSubsystem, SftpState::Ready};
        std::lock_guard lock(rig->m);
        QCOMPARE(rig->states, expected);
        QVERIFY(std::find(rig->sshStates.begin(), rig->sshStates.end(), st::ssh::SshState::Authenticating) != rig->sshStates.end());
        QCOMPARE(rig->interaction->hostKeyPrompts.load(), 0);  // AcceptNew policy
    }

    void homeDirectoryCanBeResolved() {
        auto rig = connect(m_main);
        QVERIFY(rig->ready());
        const auto r = rig->result(rig->service->canonicalize("."));
        QVERIFY2(r && !r->error, errText(r));
        QCOMPARE(QString::fromStdString(r->text), QStringLiteral("/"));  // the test server is chrooted
    }

    void wrongPasswordFailsWithAnAuthenticationError() {
        auto interaction = okInteraction();
        interaction->passwordValue = "definitely-wrong";
        Rig rig(passwordConfig(m_main.port()), std::make_shared<st::security::InMemoryHostKeyStore>(), interaction);
        QVERIFY(rig.waitFor([&] { return rig.isFinished; }, 60000));
        QVERIFY2(rig.finished.kind == SftpErrorKind::AuthenticationFailed,
                 qPrintable(QStringLiteral("%1: %2").arg(toString(rig.finished.kind), QString::fromStdString(rig.finished.message))));
        QCOMPARE(rig.service->state(), SftpState::Closed);
        QVERIFY(rig.sawState(SftpState::Failed));
        QVERIFY(!rig.sawState(SftpState::Ready));
        QVERIFY(std::holds_alternative<SftpError>(rig.service->listDirectory(SftpPath::root())));  // NotConnected
    }

    void unknownHostKeyIsRejectedUnderStrictPolicy() {
        auto cfg = passwordConfig(m_main.port());
        cfg.hostKeyPolicy = st::ssh::HostKeyPolicy::Strict;
        Rig rig(cfg, std::make_shared<st::security::InMemoryHostKeyStore>(), okInteraction());
        QVERIFY(rig.waitFor([&] { return rig.isFinished; }));
        QCOMPARE(rig.finished.kind, SftpErrorKind::HostKeyRejected);
        QCOMPARE(rig.interaction->passwordPrompts.load(), 0);  // credentials are never sent before the host key is trusted
    }

    void changedHostKeyIsRejectedAndNoCredentialsAreSent() {
        // Learn the server's key, then present a store that holds a different key for the same host.
        auto learned = std::make_shared<st::security::InMemoryHostKeyStore>();
        {
            Rig first(passwordConfig(m_main.port()), learned, okInteraction());
            QVERIFY(first.ready());
        }
        auto tampered = std::make_shared<st::security::InMemoryHostKeyStore>();
        const std::string other = "AAAAC3NzaC1lZDI1NTE5AAAAIPlaceholderKeyThatDoesNotMatchTheRealServerKey0000";
        QVERIFY(tampered->add({"127.0.0.1", m_main.port(), "ssh-ed25519", other}));
        auto interaction = okInteraction();
        interaction->hostKey = st::ssh::HostKeyDecision::Reject;
        auto cfg = passwordConfig(m_main.port());
        cfg.hostKeyPolicy = st::ssh::HostKeyPolicy::AcceptNew;  // even trust-on-first-use must refuse a CHANGED key
        Rig rig(cfg, tampered, interaction);
        QVERIFY(rig.waitFor([&] { return rig.isFinished; }));
        QCOMPARE(rig.finished.kind, SftpErrorKind::HostKeyChanged);
        QCOMPARE(interaction->passwordPrompts.load(), 0);
    }

    void unknownHostKeyIsSavedInTheSharedStore() {
        auto store = std::make_shared<st::security::InMemoryHostKeyStore>();
        auto cfg = passwordConfig(m_main.port());
        cfg.hostKeyPolicy = st::ssh::HostKeyPolicy::Ask;
        auto interaction = okInteraction();
        interaction->hostKey = st::ssh::HostKeyDecision::AcceptAndSave;
        {
            Rig rig(cfg, store, interaction);
            QVERIFY(rig.ready());
        }
        QCOMPARE(interaction->hostKeyPrompts.load(), 1);
        QVERIFY(!store->trustedKeyTypes("127.0.0.1", m_main.port()).empty());  // the SAME HostKeyStore API the terminal uses
        // A second connection (a later SFTP browser, or a terminal) no longer asks.
        Rig again(cfg, store, interaction);
        QVERIFY(again.ready());
        QCOMPARE(interaction->hostKeyPrompts.load(), 1);
    }

    void disconnectAndReconnect() {
        auto rig = connect(m_main);
        QVERIFY(rig->ready());
        QElapsedTimer t;
        t.start();
        rig->service->requestDisconnect();
        QVERIFY(rig->waitFor([&] { return rig->isFinished; }, 10000));
        QVERIFY2(t.elapsed() < 3000, "disconnect must be prompt");
        QVERIFY(!rig->finished);  // a user-requested disconnect is not an error
        QCOMPARE(rig->service->state(), SftpState::Closed);
        QVERIFY(rig->sawState(SftpState::Closing));
        auto second = connect(m_main);  // a new service = a manual reconnect
        QVERIFY(second->ready());
    }

    void closingWhileStillConnectingIsPrompt() {
        auto i = okInteraction();
        // Cancel while the connection attempt is still in progress.
        auto cfg = passwordConfig(m_main.port());
        cfg.timeouts.handshake = std::chrono::seconds(60);
        Rig rig(cfg, std::make_shared<st::security::InMemoryHostKeyStore>(), i);
        rig.service->requestDisconnect();  // immediately
        QVERIFY(rig.waitFor([&] { return rig.isFinished; }, 10000));
        QCOMPARE(rig.service->state(), SftpState::Closed);
    }

    void serverDyingWhileIdleIsDetected() {
        sshtest::PyServer victim;
        QVERIFY(victim.start({"--host-key", m_dir.filePath("hostkey3"), "--password", kPassword, "--sftp-root", m_root}));
        auto rig = connect(victim);
        QVERIFY(rig->ready());
        victim.stop();
        QVERIFY(rig->waitFor([&] { return rig->isFinished; }, 15000));
        QCOMPARE(rig->finished.kind, SftpErrorKind::ConnectionLost);
        QVERIFY(rig->sawState(SftpState::Failed));
        QCOMPARE(rig->service->state(), SftpState::Closed);
    }

    // ---------------------------------------------------------------------------------- directories

    void listsEmptyOneAndManyEntries() {
        const QString d = fresh();
        QDir().mkpath(m_root + "/" + d + "/empty");
        writeFile(m_root + "/" + d + "/one/only.txt", "x");
        QDir().mkpath(m_root + "/" + d + "/many");
        for (int i = 0; i < 1234; ++i) {
            writeFile(QStringLiteral("%1/%2/many/f%3.dat").arg(m_root, d).arg(i, 5, 10, QLatin1Char('0')), QByteArray(1, 'x'));
        }
        auto rig = connect(m_main);
        QVERIFY(rig->ready());

        auto empty = rig->list(rp("/" + d + "/empty"));
        QVERIFY2(empty && !empty->error, errText(empty));
        QCOMPARE(empty->entries.size(), size_t(0));  // "." and ".." are not reported

        auto one = rig->list(rp("/" + d + "/one"));
        QVERIFY2(one && !one->error, errText(one));
        QCOMPARE(one->entries.size(), size_t(1));
        QCOMPARE(one->entries[0].name, std::string("only.txt"));
        QCOMPARE(one->entries[0].type, SftpFileType::Regular);
        QCOMPARE(one->entries[0].size, std::uint64_t(1));
        QVERIFY(one->entries[0].hasSize);
        QVERIFY(one->entries[0].modified.has_value());
        QVERIFY(one->entries[0].permissions.known);

        auto many = rig->list(rp("/" + d + "/many"));
        QVERIFY2(many && !many->error, errText(many));
        QCOMPARE(many->entries.size(), size_t(1234));
        QVERIFY2(many->chunks >= 3, "a 1234-entry directory must arrive in several bounded chunks");
        std::set<std::string> names;
        for (const auto& e : many->entries) names.insert(e.name);
        QCOMPARE(names.size(), size_t(1234));  // no duplicates, nothing lost across chunk boundaries
    }

    void unicodeSpacesAndPunctuationRoundTripExactly() {
        const QString d = fresh();
        const QStringList names = {QStringLiteral("plain.txt"), QStringLiteral("with space.txt"), QStringLiteral("日本語のファイル.txt"),
                                   QStringLiteral("مرحبا بالعالم.txt"), QStringLiteral("emoji-😀-file.txt"), QStringLiteral("Ünïcödé ñ.dat"),
                                   QStringLiteral("punct!@#$%^&()_+-=[]{};',.txt"), QStringLiteral("  leading and trailing  .txt"),
                                   QStringLiteral("dots...in...name"), QStringLiteral("tab\there.txt")};
        for (const QString& n : names) {
            if (!writeFile(m_root + "/" + d + "/" + n, "x")) {
                continue;  // a name Windows itself cannot create (e.g. the tab) is simply not part of this run
            }
        }
        auto rig = connect(m_main);
        QVERIFY(rig->ready());
        auto l = rig->list(rp("/" + d));
        QVERIFY2(l && !l->error, errText(l));
        int verified = 0;
        for (const QString& n : names) {
            if (QFileInfo::exists(m_root + "/" + d + "/" + n)) {
                QVERIFY2(find(*l, n.toStdString()) != nullptr, qPrintable(n));
                ++verified;
            }
        }
        QVERIFY(verified >= 8);
        // ... and through a transfer: the exact name survives a download and an upload.
        const QString uni = QStringLiteral("日本語 ü 😀.txt");
        QVERIFY(writeFile(m_root + "/" + d + "/" + uni, "payload"));
        TransferRequest down;
        down.direction = TransferDirection::Download;
        down.remotePath = *SftpPath::parse(("/" + d + "/" + uni).toStdString());
        down.localPath = (m_work + "/" + d + "_" + uni).toStdString();
        QVERIFY(rig->waitTransfer(rig->transfer(down)).state == TransferState::Completed);
        QVERIFY(QFileInfo::exists(QString::fromStdString(down.localPath)));
        TransferRequest up;
        up.direction = TransferDirection::Upload;
        up.localPath = down.localPath;
        up.remotePath = *SftpPath::parse(("/" + d + "/up-" + uni).toStdString());
        QVERIFY(rig->waitTransfer(rig->transfer(up)).state == TransferState::Completed);
        QVERIFY(QFileInfo::exists(m_root + "/" + d + "/up-" + uni));
    }

    void longNamesAndNestedDirectories() {
        const QString d = fresh();
        const QString longName = QString(200, QLatin1Char('n')) + ".txt";
        QVERIFY(writeFile(m_root + "/" + d + "/a/b/c/d/" + longName, "deep"));
        auto rig = connect(m_main);
        QVERIFY(rig->ready());
        auto l = rig->list(rp("/" + d + "/a/b/c/d"));
        QVERIFY2(l && !l->error, errText(l));
        QVERIFY(find(*l, longName.toStdString()) != nullptr);
        auto a = rig->list(rp("/" + d + "/a"));
        QVERIFY(a && find(*a, "b") && find(*a, "b")->type == SftpFileType::Directory);
    }

    void missingAndForbiddenDirectoriesReportStructuredErrors() {
        const QString d = fresh();
        QDir().mkpath(m_root + "/" + d + "/denied_dir");
        auto rig = connect(m_main);
        QVERIFY(rig->ready());
        auto missing = rig->list(rp("/" + d + "/does-not-exist"));
        QVERIFY(missing);
        QCOMPARE(missing->error.kind, SftpErrorKind::NotFound);
        QVERIFY(!missing->error.message.empty());
        auto denied = rig->list(rp("/" + d + "/denied_dir"));
        QVERIFY(denied);
        QCOMPARE(denied->error.kind, SftpErrorKind::PermissionDenied);
        QVERIFY(QString::fromStdString(denied->error.message).contains("denied", Qt::CaseInsensitive));
        // the connection is still perfectly usable
        QVERIFY(rig->list(rp("/" + d)));
        QCOMPARE(rig->service->state(), SftpState::Ready);
    }

    void symlinksAreReportedDistinctlyAndNeverFollowedByTransfers() {
        const QString d = fresh();
        QDir().mkpath(m_root + "/" + d + "/linkhost");
        QVERIFY(writeFile(m_root + "/" + d + "/linkhost/real.txt", "real"));
        auto rig = connect(m_main);
        QVERIFY(rig->ready());
        auto l = rig->list(rp("/" + d + "/linkhost"));
        QVERIFY2(l && !l->error, errText(l));
        const SftpFileInfo* link = find(*l, "linkdir");
        QVERIFY(link != nullptr);
        QCOMPARE(link->type, SftpFileType::Symlink);
        QVERIFY(link->linkTarget.has_value());
        QCOMPARE(*link->linkTarget, std::string("."));
        QVERIFY(link->linkTargetIsDirectory);
        QVERIFY(link->isNavigable());
        QVERIFY(!link->isDirectory());  // it is NOT silently treated as a plain directory

        // A directory download must not follow the link (which points at its own parent: an endless loop if followed),
        // and must skip names that are dangerous on Windows instead of creating them anywhere.
        TransferRequest down;
        down.direction = TransferDirection::Download;
        down.isDirectory = true;
        down.remotePath = rp("/" + d + "/linkhost");
        down.localPath = (m_work + "/" + d + "_linkhost").toStdString();
        const TransferProgress p = rig->waitTransfer(rig->transfer(down));
        QCOMPARE(p.state, TransferState::Completed);
        QVERIFY(QFileInfo::exists(m_work + "/" + d + "_linkhost/real.txt"));
        QVERIFY(!QFileInfo::exists(m_work + "/" + d + "_linkhost/linkdir"));
        QVERIFY(!QFileInfo::exists(m_work + "/escape.txt"));
        QVERIFY(!QFileInfo::exists(m_work + "/" + d + "_escape.txt"));
        QCOMPARE(QDir(m_work + "/" + d + "_linkhost").entryList(QDir::AllEntries | QDir::NoDotAndDotDot).size(), 1);
        QVERIFY2(p.filesSkipped >= 5, qPrintable(QString::number(p.filesSkipped)));  // the link + the 4 unsafe names
        QCOMPARE(p.filesDone, 1u);
    }

    // -------------------------------------------------------------------------------- operations

    void createRenameStatAndDelete() {
        const QString d = fresh();
        auto rig = connect(m_main);
        QVERIFY(rig->ready());
        const SftpPath base = rp("/" + d);
        auto made = rig->result(rig->service->makeDirectory(*base.child("newdir")));
        QVERIFY2(made && !made->error, errText(made));
        QVERIFY(QFileInfo(m_root + "/" + d + "/newdir").isDir());
        auto again = rig->result(rig->service->makeDirectory(*base.child("newdir")));
        QVERIFY(again && again->error);  // already exists
        QVERIFY(writeFile(m_root + "/" + d + "/old.txt", "hello"));
        auto st = rig->result(rig->service->stat(*base.child("old.txt")));
        QVERIFY(st && !st->error && st->info);
        QCOMPARE(st->info->size, std::uint64_t(5));
        auto ren = rig->result(rig->service->rename(*base.child("old.txt"), *base.child("renamed.txt")));
        QVERIFY2(ren && !ren->error, errText(ren));
        QVERIFY(!QFileInfo::exists(m_root + "/" + d + "/old.txt") && QFileInfo::exists(m_root + "/" + d + "/renamed.txt"));
        auto gone = rig->result(rig->service->stat(*base.child("old.txt")));
        QCOMPARE(gone->error.kind, SftpErrorKind::NotFound);
        auto del = rig->result(rig->service->remove(*base.child("renamed.txt"), false));
        QVERIFY2(del && !del->error, errText(del));
        QVERIFY(!QFileInfo::exists(m_root + "/" + d + "/renamed.txt"));
        QVERIFY(std::holds_alternative<SftpError>(rig->service->remove(SftpPath::root(), true)));  // the root is protected
    }

    void nonEmptyDirectoryNeedsAnExplicitRecursiveDelete() {
        const QString d = fresh();
        QVERIFY(writeFile(m_root + "/" + d + "/tree/a/b/file.txt", "x"));
        QVERIFY(writeFile(m_root + "/" + d + "/tree/top.txt", "y"));
        auto rig = connect(m_main);
        QVERIFY(rig->ready());
        const SftpPath tree = rp("/" + d + "/tree");
        auto plain = rig->result(rig->service->remove(tree, false));
        QVERIFY(plain && plain->error);
        QVERIFY(QFileInfo::exists(m_root + "/" + d + "/tree/top.txt"));  // nothing was deleted
        auto recursive = rig->result(rig->service->remove(tree, true));
        QVERIFY2(recursive && !recursive->error, errText(recursive));
        QVERIFY(!QFileInfo::exists(m_root + "/" + d + "/tree"));
    }

    void permissionsCanBeChanged() {
        const QString d = fresh();
        QVERIFY(writeFile(m_root + "/" + d + "/f.txt", "x"));
        auto rig = connect(m_main);
        QVERIFY(rig->ready());
        const SftpPath f = rp("/" + d + "/f.txt");
        auto before = rig->result(rig->service->stat(f));
        QVERIFY(before && before->info && before->info->permissions.known);
        auto ro = rig->result(rig->service->setPermissions(f, 0444));
        QVERIFY2(ro && !ro->error, errText(ro));
        auto after = rig->result(rig->service->stat(f));
        QVERIFY(after && after->info);
        // The test server runs on Windows, where only the write bit exists; on a POSIX server all bits are applied.
        QVERIFY((after->info->permissions.bits() & 0200) == 0);
        QCOMPARE(QString::fromStdString(SftpPermissions{0100644, true}.symbolic()), QStringLiteral("rw-r--r--"));
    }

    void permissionDeniedOperationsAreReported() {
        const QString d = fresh();
        QDir().mkpath(m_root + "/" + d + "/denied_x");
        auto rig = connect(m_main);
        QVERIFY(rig->ready());
        auto r = rig->result(rig->service->makeDirectory(*rp("/" + d + "/denied_x").child("sub")));
        QVERIFY(r);
        QCOMPARE(r->error.kind, SftpErrorKind::PermissionDenied);
    }

    // ------------------------------------------------------------------------------- transfers

    void smallAndMediumFilesRoundTripWithMatchingChecksums() {
        const QString d = fresh();
        auto rig = connect(m_main);
        QVERIFY(rig->ready());
        for (const qint64 size : {qint64(0), qint64(1), qint64(1024), qint64(32768), qint64(32769), qint64(1 << 20), qint64(10 << 20)}) {
            const QString src = local(QStringLiteral("src_%1.bin").arg(size));
            const QByteArray digest = writeLargeFile(src, size);
            TransferRequest up;
            up.direction = TransferDirection::Upload;
            up.localPath = src.toStdString();
            up.remotePath = rp(QStringLiteral("/%1/up_%2.bin").arg(d).arg(size));
            const TransferProgress pu = rig->waitTransfer(rig->transfer(up));
            QVERIFY2(pu.state == TransferState::Completed, qPrintable(QString::fromStdString(pu.error.message)));
            QCOMPARE(pu.bytesDone, static_cast<std::uint64_t>(size));
            QCOMPARE(QFileInfo(QStringLiteral("%1/%2/up_%3.bin").arg(m_root, d).arg(size)).size(), size);
            QCOMPARE(sha256(QStringLiteral("%1/%2/up_%3.bin").arg(m_root, d).arg(size)), digest);

            TransferRequest down;
            down.direction = TransferDirection::Download;
            down.remotePath = up.remotePath;
            down.localPath = local(QStringLiteral("down_%1.bin").arg(size)).toStdString();
            const TransferProgress pd = rig->waitTransfer(rig->transfer(down));
            QVERIFY2(pd.state == TransferState::Completed, qPrintable(QString::fromStdString(pd.error.message)));
            QCOMPARE(sha256(QString::fromStdString(down.localPath)), digest);
            QCOMPARE(QFileInfo(QString::fromStdString(down.localPath)).size(), size);
        }
        // no temporary files were left behind on either side
        QVERIFY(QDir(m_root + "/" + d).entryList({"*.stpart"}, QDir::AllEntries | QDir::Hidden).isEmpty());
        QVERIFY(QDir(m_work).entryList({"*.stpart"}, QDir::AllEntries | QDir::Hidden).isEmpty());
        QCOMPARE(rig->service->state(), SftpState::Ready);
    }

    void hundredMegabytesStreamWithBoundedMemoryAndMatchingHashes() {
        const QString d = fresh();
        auto rig = connect(m_main);
        QVERIFY(rig->ready());
        const qint64 size = 100ll << 20;
        const QString src = local("big_src.bin");
        const QByteArray digest = writeLargeFile(src, size);
        const double baseline = workingSetMiB();
        std::atomic<bool> stopSampling{false};
        std::atomic<double> peak{baseline};
        std::thread sampler([&] {
            while (!stopSampling) {
                peak = std::max(peak.load(), workingSetMiB());
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
        });
        QElapsedTimer t;
        t.start();
        TransferRequest up;
        up.direction = TransferDirection::Upload;
        up.localPath = src.toStdString();
        up.remotePath = rp("/" + d + "/big.bin");
        const TransferProgress pu = rig->waitTransfer(rig->transfer(up), 300000);
        const qint64 upMs = t.restart();
        TransferRequest down;
        down.direction = TransferDirection::Download;
        down.remotePath = up.remotePath;
        down.localPath = local("big_down.bin").toStdString();
        const TransferProgress pd = rig->waitTransfer(rig->transfer(down), 300000);
        const qint64 downMs = t.elapsed();
        stopSampling = true;
        sampler.join();
        QCOMPARE(pu.state, TransferState::Completed);
        QCOMPARE(pd.state, TransferState::Completed);
        QCOMPARE(sha256(m_root + "/" + d + "/big.bin"), digest);
        QCOMPARE(sha256(local("big_down.bin")), digest);
        const double growth = peak.load() - baseline;
        qInfo().noquote() << QStringLiteral("100 MB upload %1 ms (%2 MB/s), download %3 ms (%4 MB/s); client working set grew %5 MiB")
                                 .arg(upMs).arg(100000.0 / upMs, 0, 'f', 1).arg(downMs).arg(100000.0 / downMs, 0, 'f', 1).arg(growth, 0, 'f', 1);
#if !defined(__SANITIZE_ADDRESS__)
        // AddressSanitizer's quarantine inflates the working set, so the bound only applies to normal builds
        QVERIFY2(growth < 48.0, qPrintable(QStringLiteral("memory grew %1 MiB for a 100 MiB transfer").arg(growth)));
#endif
        QFile::remove(src);
        QFile::remove(local("big_down.bin"));
        QFile::remove(m_root + "/" + d + "/big.bin");
    }

    void progressIsThrottledAndMonotonic() {
        const QString d = fresh();
        auto rig = connect(m_main);
        QVERIFY(rig->ready());
        const QString src = local("prog.bin");
        writeLargeFile(src, 20 << 20);
        TransferRequest up;
        up.direction = TransferDirection::Upload;
        up.localPath = src.toStdString();
        up.remotePath = rp("/" + d + "/prog.bin");
        const TransferId id = rig->transfer(up);
        const TransferProgress done = rig->waitTransfer(id);
        QCOMPARE(done.state, TransferState::Completed);
        std::lock_guard lock(rig->m);
        const auto& h = rig->history[id];
        QVERIFY(h.size() >= 3);
        std::uint64_t last = 0;
        for (const auto& p : h) {
            QVERIFY(p.bytesDone >= last);
            last = p.bytesDone;
        }
        QCOMPARE(h.front().state, TransferState::Queued);
        QCOMPARE(h.back().bytesTotal, std::uint64_t(20) << 20);
        const qint64 ms = std::max<qint64>(1, done.elapsed.count());
        // roughly one update per 100 ms plus the few state changes: never one per chunk (a 20 MiB file has 640 chunks)
        QVERIFY2(static_cast<qint64>(h.size()) <= ms / 100 + 12, qPrintable(QStringLiteral("%1 updates in %2 ms").arg(h.size()).arg(ms)));
    }

    void conflictPoliciesApplyInBothDirections() {
        const QString d = fresh();
        auto rig = connect(m_main);
        QVERIFY(rig->ready());
        const QString src = local("conf.txt");
        QVERIFY(writeFile(src, "NEW"));
        QVERIFY(writeFile(m_root + "/" + d + "/conf.txt", "OLD"));
        const auto upload = [&](ConflictPolicy p) {
            TransferRequest r;
            r.direction = TransferDirection::Upload;
            r.localPath = src.toStdString();
            r.remotePath = rp("/" + d + "/conf.txt");
            r.conflict = p;
            return rig->waitTransfer(rig->transfer(r));
        };
        auto remoteText = [&](const QString& n) { QFile f(m_root + "/" + d + "/" + n); f.open(QIODevice::ReadOnly); return f.readAll(); };
        QCOMPARE(upload(ConflictPolicy::Fail).error.kind, SftpErrorKind::AlreadyExists);
        QCOMPARE(remoteText("conf.txt"), QByteArray("OLD"));
        const TransferProgress skipped = upload(ConflictPolicy::Skip);
        QCOMPARE(skipped.state, TransferState::Completed);
        QCOMPARE(skipped.filesSkipped, 1u);
        QCOMPARE(remoteText("conf.txt"), QByteArray("OLD"));
        QCOMPARE(upload(ConflictPolicy::Rename).state, TransferState::Completed);
        QCOMPARE(remoteText("conf.txt"), QByteArray("OLD"));
        QCOMPARE(remoteText("conf (1).txt"), QByteArray("NEW"));
        QCOMPARE(upload(ConflictPolicy::Overwrite).state, TransferState::Completed);
        QCOMPARE(remoteText("conf.txt"), QByteArray("NEW"));

        const QString target = local("conf_down.txt");
        QVERIFY(writeFile(target, "LOCALOLD"));
        const auto download = [&](ConflictPolicy p) {
            TransferRequest r;
            r.direction = TransferDirection::Download;
            r.remotePath = rp("/" + d + "/conf.txt");
            r.localPath = target.toStdString();
            r.conflict = p;
            return rig->waitTransfer(rig->transfer(r));
        };
        auto localText = [&](const QString& p) { QFile f(p); f.open(QIODevice::ReadOnly); return f.readAll(); };
        QCOMPARE(download(ConflictPolicy::Fail).error.kind, SftpErrorKind::AlreadyExists);
        QCOMPARE(download(ConflictPolicy::Skip).filesSkipped, 1u);
        QCOMPARE(localText(target), QByteArray("LOCALOLD"));
        QCOMPARE(download(ConflictPolicy::Rename).state, TransferState::Completed);
        QCOMPARE(localText(local("conf_down (1).txt")), QByteArray("NEW"));
        QCOMPARE(download(ConflictPolicy::Overwrite).state, TransferState::Completed);
        QCOMPARE(localText(target), QByteArray("NEW"));
    }

    // Phase 14 (2.3): a download that replaces a local file keeps that file's access rights, as uploads do.
    void downloadsKeepTheReplacedFilesAccessRights() {
        const QString d = fresh();
        QVERIFY(writeFile(m_root + "/" + d + "/doc.txt", "downloaded"));
        auto rig = connect(m_main);
        QVERIFY(rig->ready());
        const auto download = [&](const QString& target, ConflictPolicy policy) {
            TransferRequest r;
            r.direction = TransferDirection::Download;
            r.remotePath = rp("/" + d + "/doc.txt");
            r.localPath = target.toStdString();
            r.conflict = policy;
            return rig->waitTransfer(rig->transfer(r));
        };
        // A file only this user can open.
        const QString mine = local("mine.txt");
        QVERIFY(!st::platform::win::writeNewFile(nativePath(mine), "old", st::platform::win::NewFileAccess::UserOnly));
        QCOMPARE(download(mine, ConflictPolicy::Overwrite).state, TransferState::Completed);
        QCOMPARE(contents(mine), QByteArray("downloaded"));
        std::string why;
        QVERIFY2(st::platform::win::isUserOnlyFile(nativePath(mine), &why), why.c_str());
        // An access list of its own: the same list afterwards, entry for entry.
        const QString custom = local("custom.txt");
        QVERIFY(writeFile(custom, "old"));
        QVERIFY(setAccessList(custom, L"D:P(A;;FA;;;OW)(A;;FA;;;BA)(A;;FR;;;WD)"));
        const QString before = accessList(custom);
        QVERIFY(before.contains("WD"));
        QCOMPARE(download(custom, ConflictPolicy::Overwrite).state, TransferState::Completed);
        QCOMPARE(contents(custom), QByteArray("downloaded"));
        QCOMPARE(accessList(custom), before);
        // A file that inherits from its folder goes on inheriting; a new file inherits as it always did.
        const QString plain = local("plain.txt");
        QVERIFY(writeFile(plain, "old"));
        const QString inherited = accessList(plain);
        QCOMPARE(download(plain, ConflictPolicy::Overwrite).state, TransferState::Completed);
        QCOMPARE(contents(plain), QByteArray("downloaded"));
        QCOMPARE(accessList(plain), inherited);
        const QString brandNew = local("brandnew.txt");
        QCOMPARE(download(brandNew, ConflictPolicy::Fail).state, TransferState::Completed);
        QCOMPARE(accessList(brandNew), inherited);
        QCOMPARE(QDir(m_work).entryList({"*.stpart"}, QDir::AllEntries | QDir::Hidden).size(), 0);
    }

    // 2.3: the connection is cut while a user-only file is being replaced (the server drops it every 256 KiB): the old
    // file stays as it was until the last resumed attempt is complete, and the new content is never in a file that
    // more accounts can open than the old one.
    void aCutDownloadLeavesTheOldFileIntactAndPrivate() {
        const QString d = fresh();
        const QByteArray data = pseudoRandom(900 * 1024);
        QVERIFY(writeFile(m_root + "/" + d + "/drop_after_secret.bin", data));
        const QString target = local("secret.bin");
        QVERIFY(!st::platform::win::writeNewFile(nativePath(target), "old secret", st::platform::win::NewFileAccess::UserOnly));
        const QString before = accessList(target);
        TransferRequest request;
        request.direction = TransferDirection::Download;
        request.remotePath = rp("/" + d + "/drop_after_secret.bin");
        request.localPath = target.toStdString();
        request.conflict = ConflictPolicy::Overwrite;
        int cuts = 0;
        TransferProgress p;
        for (int attempt = 0; attempt < 12; ++attempt) {
            auto rig = connect(m_main);
            QVERIFY(rig->ready());
            p = rig->waitTransfer(rig->transfer(request));
            if (p.state == TransferState::Completed) break;
            ++cuts;
            QCOMPARE(p.error.kind, SftpErrorKind::ConnectionLost);
            QCOMPARE(contents(target), QByteArray("old secret"));
            QCOMPARE(accessList(target), before);
            QVERIFY(p.resume.has_value());
            std::string why;
            QVERIFY2(st::platform::win::isUserOnlyFile(nativePath(QString::fromStdString(p.resume->partialPath)), &why), why.c_str());
            request.resume = p.resume;
        }
        QCOMPARE(p.state, TransferState::Completed);
        QVERIFY2(cuts >= 2, "the server was expected to cut the connection more than once");
        QVERIFY(p.resumedFrom > 0);
        QCOMPARE(contents(target), data);
        QCOMPARE(accessList(target), before);
        QCOMPARE(QDir(m_work).entryList({"*.stpart"}, QDir::AllEntries | QDir::Hidden).size(), 0);
    }

    // 2.3: the file to be replaced is open in another program: the download fails, the old file stays as it was.
    void aDownloadOntoAFileInUseLeavesItAlone() {
        const QString d = fresh();
        QVERIFY(writeFile(m_root + "/" + d + "/busy.txt", "downloaded"));
        const QString target = local("busy.txt");
        QVERIFY(!st::platform::win::writeNewFile(nativePath(target), "in use", st::platform::win::NewFileAccess::UserOnly));
        auto rig = connect(m_main);
        QVERIFY(rig->ready());
        TransferRequest r;
        r.direction = TransferDirection::Download;
        r.remotePath = rp("/" + d + "/busy.txt");
        r.localPath = target.toStdString();
        r.conflict = ConflictPolicy::Overwrite;
        const HANDLE open = CreateFileW(nativePath(target).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        QVERIFY(open != INVALID_HANDLE_VALUE);
        const TransferProgress failed = rig->waitTransfer(rig->transfer(r));
        CloseHandle(open);
        QCOMPARE(failed.state, TransferState::Failed);
        QCOMPARE(failed.error.kind, SftpErrorKind::LocalIo);
        QCOMPARE(contents(target), QByteArray("in use"));
        QCOMPARE(QDir(m_work).entryList({"*.stpart"}, QDir::AllEntries | QDir::Hidden).size(), 0);
        QCOMPARE(rig->waitTransfer(rig->transfer(r)).state, TransferState::Completed);
        QCOMPARE(contents(target), QByteArray("downloaded"));
        QVERIFY(st::platform::win::isUserOnlyFile(nativePath(target)));
    }

    // 2.3, the second way: ReplaceFileW fails while another program (a virus scanner, say) has the new file open; the
    // copied access list and a rename do the same job.
    void replacingWorksWhileAnotherProgramReadsTheNewFile() {
        const QString target = local("scanned.txt");
        const QString fresh = local("scanned.new");
        QVERIFY(writeFile(target, "old"));
        QVERIFY(setAccessList(target, L"D:P(A;;FA;;;OW)(A;;FA;;;BA)(A;;FR;;;WD)"));
        const QString before = accessList(target);
        QVERIFY(!st::platform::win::writeNewFile(nativePath(fresh), "new", st::platform::win::NewFileAccess::UserOnly));
        const HANDLE scanner = CreateFileW(nativePath(fresh).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        QVERIFY(scanner != INVALID_HANDLE_VALUE);
        QVERIFY(!ReplaceFileW(nativePath(target).c_str(), nativePath(fresh).c_str(), nullptr, 0, nullptr, nullptr));  // the premise
        QCOMPARE(contents(target), QByteArray("old"));
        const auto result = st::platform::win::replaceFileKeepingAccess(nativePath(target), nativePath(fresh));
        CloseHandle(scanner);
        QVERIFY(!result.error);
        QVERIFY(result.accessKept);
        QCOMPARE(contents(target), QByteArray("new"));
        QCOMPARE(accessList(target), before);
        QVERIFY(!QFileInfo::exists(fresh));
    }

    // Phase 15: another program holds the finished file for a moment and does not allow moving it (a child process that
    // inherited the handle did, and a virus scanner can). 1.0.0 tried once, and the whole download failed.
    void aFileThatIsBrieflyInUseIsStillPutInPlace_data() {
        QTest::addColumn<bool>("exists");
        QTest::newRow("new file") << false;
        QTest::newRow("replaces a file") << true;
    }
    void aFileThatIsBrieflyInUseIsStillPutInPlace() {
        QFETCH(bool, exists);
        const QString target = local(exists ? "busy_old.bin" : "busy_new.bin");
        const QString fresh = target + ".part";
        const auto hold = [&] { return CreateFileW(nativePath(fresh).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr); };
        if (exists) QVERIFY(writeFile(target, "old"));
        QVERIFY(writeFile(fresh, "new"));
        HANDLE holder = hold();
        QVERIFY(holder != INVALID_HANDLE_VALUE);
        QVERIFY(!MoveFileExW(nativePath(fresh).c_str(), nativePath(target).c_str(), MOVEFILE_REPLACE_EXISTING));  // the premise
        std::thread release([holder] {
            Sleep(400);
            CloseHandle(holder);
        });
        const auto result = st::platform::win::replaceFileKeepingAccess(nativePath(target), nativePath(fresh));
        release.join();
        QVERIFY2(!result.error, result.error ? result.error->describe().c_str() : "");
        QCOMPARE(contents(target), QByteArray("new"));
        QVERIFY(!QFileInfo::exists(fresh));
        // Held for good: it gives up after about two seconds, and both files are as they were.
        QVERIFY(writeFile(fresh, "newer"));
        holder = hold();
        QElapsedTimer t;
        t.start();
        const auto refused = st::platform::win::replaceFileKeepingAccess(nativePath(target), nativePath(fresh));
        const qint64 waited = t.elapsed();
        CloseHandle(holder);
        QVERIFY(refused.error.has_value());
        QVERIFY2(waited >= 1900 && waited < 4000, qPrintable(QString::number(waited)));
        QCOMPARE(contents(target), QByteArray("new"));
        QCOMPARE(contents(fresh), QByteArray("newer"));
    }

    void directoriesUploadAndDownloadWithStructureIntact() {
        const QString d = fresh();
        const QString tree = local("tree_" + d);
        QVERIFY(writeFile(tree + "/a.txt", "A"));
        QVERIFY(writeFile(tree + "/sub/b.txt", "BB"));
        QVERIFY(writeFile(tree + "/sub/deeper/日本語.txt", "CCC"));
        QDir().mkpath(tree + "/emptydir");
        auto rig = connect(m_main);
        QVERIFY(rig->ready());
        TransferRequest up;
        up.direction = TransferDirection::Upload;
        up.isDirectory = true;
        up.localPath = tree.toStdString();
        up.remotePath = rp("/" + d + "/copy");
        const TransferProgress pu = rig->waitTransfer(rig->transfer(up));
        QVERIFY2(pu.state == TransferState::Completed, qPrintable(QString::fromStdString(pu.error.message)));
        QCOMPARE(pu.filesDone, 3u);
        QCOMPARE(pu.bytesTotal, std::uint64_t(6));
        QVERIFY(QFileInfo::exists(m_root + "/" + d + "/copy/sub/deeper/日本語.txt"));
        QVERIFY(QFileInfo(m_root + "/" + d + "/copy/emptydir").isDir());

        TransferRequest down;
        down.direction = TransferDirection::Download;
        down.isDirectory = true;
        down.remotePath = rp("/" + d + "/copy");
        down.localPath = local("round_" + d).toStdString();
        const TransferProgress pd = rig->waitTransfer(rig->transfer(down));
        QCOMPARE(pd.state, TransferState::Completed);
        QCOMPARE(pd.filesDone, 3u);
        QCOMPARE(sha256(local("round_" + d + "/sub/deeper/日本語.txt")), sha256(tree + "/sub/deeper/日本語.txt"));
        QVERIFY(QFileInfo(local("round_" + d + "/emptydir")).isDir());
    }

    void transferErrorsAreStructured() {
        const QString d = fresh();
        QVERIFY(writeFile(m_root + "/" + d + "/denied_file.txt", "secret-ish"));
        QVERIFY(writeFile(m_root + "/" + d + "/fail_read.bin", pseudoRandom(300 * 1024)));
        auto rig = connect(m_main);
        QVERIFY(rig->ready());
        TransferRequest r;
        r.direction = TransferDirection::Download;
        // permission denied on the remote
        r.remotePath = rp("/" + d + "/denied_file.txt");
        r.localPath = local("denied.txt").toStdString();
        TransferProgress p = rig->waitTransfer(rig->transfer(r));
        QCOMPARE(p.state, TransferState::Failed);
        QCOMPARE(p.error.kind, SftpErrorKind::PermissionDenied);
        // missing remote file
        r.remotePath = rp("/" + d + "/nope.txt");
        p = rig->waitTransfer(rig->transfer(r));
        QCOMPARE(p.error.kind, SftpErrorKind::NotFound);
        // remote I/O error in the middle of the file: the partial local file is removed
        r.remotePath = rp("/" + d + "/fail_read.bin");
        r.localPath = local("fail_read_out.bin").toStdString();
        p = rig->waitTransfer(rig->transfer(r));
        QCOMPARE(p.state, TransferState::Failed);
        QCOMPARE(p.error.kind, SftpErrorKind::RemoteIo);
        QVERIFY(!QFileInfo::exists(local("fail_read_out.bin")));
        QVERIFY(QDir(m_work).entryList({"*.stpart"}, QDir::AllEntries | QDir::Hidden).isEmpty());
        // local failures: a missing source, and a destination below a plain file
        TransferRequest up;
        up.direction = TransferDirection::Upload;
        up.localPath = local("does-not-exist.bin").toStdString();
        up.remotePath = rp("/" + d + "/x.bin");
        p = rig->waitTransfer(rig->transfer(up));
        QCOMPARE(p.error.kind, SftpErrorKind::LocalIo);
        QVERIFY(writeFile(local("iamafile"), "x"));
        r.remotePath = rp("/" + d + "/denied_file.txt");  // reachable remote, unusable local target
        TransferRequest ok;
        ok.direction = TransferDirection::Download;
        QVERIFY(writeFile(m_root + "/" + d + "/fine.txt", "fine"));
        ok.remotePath = rp("/" + d + "/fine.txt");
        ok.localPath = local("iamafile/child.txt").toStdString();
        p = rig->waitTransfer(rig->transfer(ok));
        QCOMPARE(p.state, TransferState::Failed);
        QCOMPARE(p.error.kind, SftpErrorKind::LocalIo);
        // none of this disturbed the session
        QCOMPARE(rig->service->state(), SftpState::Ready);
        QVERIFY(rig->list(rp("/" + d)));
    }

    // ----------------------------------------------------------------- cancellation and concurrency

    void cancellingAnUploadStopsItRemovesTheTemporaryFileAndIsPrompt() {
        const QString d = fresh(m_slowRoot);
        const QString src = local("cancel_src.bin");
        writeLargeFile(src, 20 << 20);
        auto rig = connect(m_slow);
        QVERIFY(rig->ready());
        TransferRequest up;
        up.direction = TransferDirection::Upload;
        up.localPath = src.toStdString();
        up.remotePath = rp("/" + d + "/cancelled.bin");
        const TransferId id = rig->transfer(up);
        QVERIFY(rig->waitFor([&] { return !rig->history[id].empty() && rig->history[id].back().bytesDone > 64 * 1024; }, 30000));
        QElapsedTimer t;
        t.start();
        rig->service->cancelTransfer(id);
        const TransferProgress p = rig->waitTransfer(id, 20000);
        const qint64 latency = t.elapsed();
        QCOMPARE(p.state, TransferState::Cancelled);
        QCOMPARE(p.error.kind, SftpErrorKind::Cancelled);
        QVERIFY2(latency < 2000, qPrintable(QStringLiteral("cancel took %1 ms").arg(latency)));
        QVERIFY(p.bytesDone < static_cast<std::uint64_t>(20 << 20));
        QVERIFY(!QFileInfo::exists(m_slowRoot + "/" + d + "/cancelled.bin"));
        QVERIFY(QDir(m_slowRoot + "/" + d).entryList({"*.stpart"}, QDir::AllEntries | QDir::Hidden).isEmpty());
        QVERIFY(p.keptPartial.empty());
        QCOMPARE(rig->service->state(), SftpState::Ready);
        QVERIFY(rig->list(rp("/" + d)));  // the connection survived the cancellation
        qInfo() << "cancel latency ms:" << latency;
    }

    void cancellingADownloadRemovesThePartialLocalFile() {
        const QString d = fresh(m_slowRoot);
        writeLargeFile(m_slowRoot + "/" + d + "/dl.bin", 20 << 20);
        auto rig = connect(m_slow);
        QVERIFY(rig->ready());
        TransferRequest down;
        down.direction = TransferDirection::Download;
        down.remotePath = rp("/" + d + "/dl.bin");
        down.localPath = local("cancel_dl.bin").toStdString();
        const TransferId id = rig->transfer(down);
        QVERIFY(rig->waitFor([&] { return !rig->history[id].empty() && rig->history[id].back().bytesDone > 64 * 1024; }, 30000));
        rig->service->cancelTransfer(id);
        QCOMPARE(rig->waitTransfer(id, 20000).state, TransferState::Cancelled);
        QVERIFY(!QFileInfo::exists(local("cancel_dl.bin")));
        QVERIFY(QDir(m_work).entryList({"*.stpart"}, QDir::AllEntries | QDir::Hidden).isEmpty());
    }

    void queuedTransfersCanBeCancelledBeforeTheyStart() {
        const QString d = fresh(m_slowRoot);
        const QString src = local("q_src.bin");
        writeLargeFile(src, 4 << 20);
        SftpServiceOptions o;
        o.maxActiveTransfers = 1;
        auto rig = connect(m_slow, o);
        QVERIFY(rig->ready());
        std::vector<TransferId> ids;
        for (int i = 0; i < 3; ++i) {
            TransferRequest up;
            up.direction = TransferDirection::Upload;
            up.localPath = src.toStdString();
            up.remotePath = rp(QStringLiteral("/%1/q%2.bin").arg(d).arg(i));
            ids.push_back(rig->transfer(up));
        }
        QVERIFY(rig->waitFor([&] { return !rig->history[ids[0]].empty() && rig->history[ids[0]].back().state == TransferState::Running; }));
        rig->service->cancelTransfer(ids[2]);  // still queued behind the first two
        QCOMPARE(rig->waitTransfer(ids[2], 20000).state, TransferState::Cancelled);
        rig->service->cancelAllTransfers();
        QCOMPARE(rig->waitTransfer(ids[0], 20000).state, TransferState::Cancelled);
        QCOMPARE(rig->waitTransfer(ids[1], 20000).state, TransferState::Cancelled);
        QVERIFY(rig->waitFor([&] { return rig->service->state() == SftpState::Ready; }));
        QVERIFY(QDir(m_slowRoot + "/" + d).entryList(QDir::Files | QDir::Hidden).isEmpty());
        QVERIFY(rig->sawState(SftpState::Cancelling));
    }

    void concurrencyIsBoundedAndTransfersInterleaveWithRequests() {
        const QString d = fresh();
        const QString src = local("c_src.bin");
        writeLargeFile(src, 8 << 20);
        SftpServiceOptions o;
        o.maxActiveTransfers = 2;
        auto rig = connect(m_main, o);
        QVERIFY(rig->ready());
        std::vector<TransferId> ids;
        for (int i = 0; i < 6; ++i) {
            TransferRequest up;
            up.direction = TransferDirection::Upload;
            up.localPath = src.toStdString();
            up.remotePath = rp(QStringLiteral("/%1/c%2.bin").arg(d).arg(i));
            ids.push_back(rig->transfer(up));
        }
        // while transfers are running, a listing is served promptly (control requests are served between chunks)
        QVERIFY(rig->waitFor([&] { return rig->history[ids[0]].size() > 1; }));
        QElapsedTimer t;
        t.start();
        QVERIFY(rig->list(rp("/" + d), 10000));
        QVERIFY2(t.elapsed() < 3000, qPrintable(QString::number(t.elapsed())));
        for (TransferId id : ids) {
            QCOMPARE(rig->waitTransfer(id).state, TransferState::Completed);
        }
        QVERIFY(rig->sawState(SftpState::Busy));
        std::lock_guard lock(rig->m);
        QCOMPARE(rig->peakActive, size_t(2));  // never more than the limit, and the limit is actually used
    }

    void startingTransfersWhileDisconnectedIsRefused() {
        auto interaction = okInteraction();
        interaction->passwordValue = "wrong";
        Rig rig(passwordConfig(m_main.port()), std::make_shared<st::security::InMemoryHostKeyStore>(), interaction);
        QVERIFY(rig.waitFor([&] { return rig.isFinished; }, 60000));
        TransferRequest r;
        r.localPath = "x";
        r.remotePath = rp("/x");
        auto id = rig.service->startTransfer(r);
        QVERIFY(std::holds_alternative<SftpError>(id));
        QCOMPARE(std::get<SftpError>(id).kind, SftpErrorKind::NotConnected);
    }

    // ------------------------------------------------------------------------ connection loss

    void connectionLossDuringATransferFailsEverythingCleanly() {
        const QString d = fresh();
        QVERIFY(writeFile(m_root + "/" + d + "/drop_after.bin", pseudoRandom(4 << 20)));
        QVERIFY(writeFile(m_root + "/" + d + "/other.bin", pseudoRandom(1 << 20)));
        SftpServiceOptions o;
        o.maxActiveTransfers = 1;
        auto rig = connect(m_main, o);
        QVERIFY(rig->ready());
        TransferRequest first;
        first.direction = TransferDirection::Download;
        first.remotePath = rp("/" + d + "/drop_after.bin");
        first.localPath = local("dropped.bin").toStdString();
        TransferRequest second = first;
        second.remotePath = rp("/" + d + "/other.bin");
        second.localPath = local("never.bin").toStdString();
        const TransferId a = rig->transfer(first);
        const TransferId b = rig->transfer(second);  // queued behind the first
        QElapsedTimer t;
        t.start();
        const TransferProgress pa = rig->waitTransfer(a, 60000);
        const TransferProgress pb = rig->waitTransfer(b, 60000);
        QVERIFY2(t.elapsed() < 30000, "a dead connection must not hang the worker");
        QCOMPARE(pa.state, TransferState::Failed);
        QCOMPARE(pa.error.kind, SftpErrorKind::ConnectionLost);
        QCOMPARE(pb.state, TransferState::Failed);  // never started: failed, not silently dropped
        QVERIFY(rig->waitFor([&] { return rig->isFinished; }, 20000));
        QCOMPARE(rig->finished.kind, SftpErrorKind::ConnectionLost);
        QCOMPARE(rig->service->state(), SftpState::Closed);
        QVERIFY(rig->sawState(SftpState::Failed));
        QVERIFY(!QFileInfo::exists(local("dropped.bin")));
        QVERIFY(!QFileInfo::exists(local("never.bin")));
        // Phase 9: the interrupted single-file download keeps its partial for a resume and says exactly where it is;
        // the transfer that never started leaves nothing.
        QVERIFY(pa.resume.has_value());
        QVERIFY(!pb.resume.has_value());
        QVERIFY(QFileInfo::exists(QString::fromStdString(pa.resume->partialPath)));
        QCOMPARE(QString::fromStdString(pa.resume->targetPath), local("dropped.bin"));
        QCOMPARE(QString::fromStdString(pa.resume->sourcePath), QString::fromStdString(first.remotePath.str()));
        QCOMPARE(pa.resume->sourceSize, std::uint64_t(4 << 20));
        QCOMPARE(QDir(m_work).entryList({"*.stpart"}, QDir::AllEntries | QDir::Hidden).size(), 1);
        QFile::remove(QString::fromStdString(pa.resume->partialPath));
    }

    void gracefulCloseCancelsTransfersAndCleansUpRemoteTemporaries() {
        const QString d = fresh(m_slowRoot);
        const QString src = local("g_src.bin");
        writeLargeFile(src, 20 << 20);
        auto rig = connect(m_slow);
        QVERIFY(rig->ready());
        TransferRequest up;
        up.direction = TransferDirection::Upload;
        up.localPath = src.toStdString();
        up.remotePath = rp("/" + d + "/g.bin");
        const TransferId id = rig->transfer(up);
        QVERIFY(rig->waitFor([&] { return !rig->history[id].empty() && rig->history[id].back().bytesDone > 64 * 1024; }, 30000));
        QElapsedTimer t;
        t.start();
        rig->service->close();
        QVERIFY(rig->waitFor([&] { return rig->isFinished; }, 15000));
        QVERIFY2(t.elapsed() < 5000, qPrintable(QString::number(t.elapsed())));
        QVERIFY(!rig->finished);
        QCOMPARE(rig->waitTransfer(id).state, TransferState::Cancelled);
        QVERIFY(QDir(m_slowRoot + "/" + d).entryList(QDir::Files | QDir::Hidden).isEmpty());  // no .stpart left on the server
    }

    void immediateDisconnectDuringATransferIsBoundedAndSafe() {
        const QString d = fresh(m_slowRoot);
        const QString src = local("i_src.bin");
        writeLargeFile(src, 20 << 20);
        auto rig = connect(m_slow);
        QVERIFY(rig->ready());
        TransferRequest up;
        up.direction = TransferDirection::Upload;
        up.localPath = src.toStdString();
        up.remotePath = rp("/" + d + "/i.bin");
        const TransferId id = rig->transfer(up);
        QVERIFY(rig->waitFor([&] { return !rig->history[id].empty() && rig->history[id].back().bytesDone > 64 * 1024; }, 30000));
        QElapsedTimer t;
        t.start();
        rig->service->requestDisconnect();
        QVERIFY(rig->waitFor([&] { return rig->isFinished; }, 15000));
        QVERIFY2(t.elapsed() < 5000, qPrintable(QString::number(t.elapsed())));
        const TransferProgress p = rig->waitTransfer(id);
        QVERIFY(isFinal(p.state));
        QVERIFY(!QFileInfo::exists(m_slowRoot + "/" + d + "/i.bin"));  // a partial file is never published under the real name
    }

    // ---------------------------------------------------------------------------------- security

    void fileContentsNeverReachTheLogOrNotices() {
        const QString d = fresh();
        const QString src = local("sentinel.txt");
        QVERIFY(writeFile(src, QByteArray(kFileSentinel) + "\n"));
        auto rig = connect(m_main);
        QVERIFY(rig->ready());
        TransferRequest up;
        up.direction = TransferDirection::Upload;
        up.localPath = src.toStdString();
        up.remotePath = rp("/" + d + "/sentinel.txt");
        QCOMPARE(rig->waitTransfer(rig->transfer(up)).state, TransferState::Completed);
        TransferRequest down;
        down.direction = TransferDirection::Download;
        down.remotePath = up.remotePath;
        down.localPath = local("sentinel_back.txt").toStdString();
        QCOMPARE(rig->waitTransfer(rig->transfer(down)).state, TransferState::Completed);
        std::lock_guard lock(rig->m);
        for (const auto& n : rig->notices) {
            QVERIFY(n.find(kFileSentinel) == std::string::npos);
            QVERIFY(n.find(kPassword) == std::string::npos);
        }
        // (the log itself is scanned in cleanupTestCase)
    }
};

QTEST_GUILESS_MAIN(SftpServiceTest)
#include "test_sftp_service.moc"
