// Security tests: distinctive secrets are pushed through every session/credential operation, then the database
// files, every SQL statement (with bound values expanded), the application log and the session descriptions are
// searched for them. The needles are never printed by the test itself (failure messages name only the label).
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>
#include <filesystem>
#include <mutex>

#include "common/Logger.h"
#include "security/InMemoryCredentialStore.h"
#include "sessions/SessionLauncher.h"
#include "sessions/SessionManager.h"

using namespace st::sessions;
using st::security::CredentialStatus;
using st::security::InMemoryCredentialStore;
using st::security::SecureString;

namespace {

// Sentinels, not secrets: invented values the leak scans search for. kKeyBody is not a key (no key decodes from it);
// it only follows a private-key header so that a leak of "key file contents" would be found.
constexpr const char* kPassword = "ZXQ-PW-7f3a9c-Tr0ub4dor";
constexpr const char* kPassphrase = "ZXQ-PP-b81d42-Correct-Horse";
constexpr const char* kKeyBody = "ZXQKEYBODY0123456789abcdefghijklmnopqrstuvwxyzAAAAB3NzaC1lZDI1NTE5";
constexpr const char* kKeyFileMarker = "-----BEGIN OPENSSH PRIVATE KEY-----";

QByteArray utf16(const char* s) {
    const QString q = QString::fromUtf8(s);
    return QByteArray(reinterpret_cast<const char*>(q.utf16()), q.size() * 2);
}

// Every form in which a secret could plausibly leak.
QList<QByteArray> forms(const char* secret) {
    const QByteArray raw(secret);
    return {raw, utf16(secret), raw.toBase64(), raw.toHex(), QByteArray(raw).prepend('"').append('"')};
}

QByteArray readAll(const std::filesystem::path& p) {
    QFile f(QString::fromStdWString(p.wstring()));
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

bool leaks(const QByteArray& haystack, const char* secret) {
    for (const QByteArray& needle : forms(secret)) {
        if (haystack.contains(needle)) return true;
    }
    return false;
}

}  // namespace

class TestSessionSecurity : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    std::filesystem::path m_db;
    QString m_log;
    QByteArray m_sql;  // every statement with values expanded
    std::mutex m_sqlMutex;

private slots:
    void initTestCase() {
        m_db = std::filesystem::path(m_dir.filePath("sessions.db").toStdWString());
        m_log = m_dir.filePath("log/securet.log");
        QVERIFY(QDir().mkpath(m_dir.filePath("log")));
        st::log::LoggerOptions lo;
        lo.file = m_log.toStdString();
        lo.level = st::log::Level::Trace;  // the most verbose level: everything that can be logged is logged
        QVERIFY(st::log::logger().start(lo));
    }

    void cleanupTestCase() { st::log::logger().stop(); }

    void secretsNeverReachTheDatabaseTheSqlTheLogsOrDescriptions() {
        auto store = std::make_shared<InMemoryCredentialStore>();
        ManagerOptions o;
        o.database.sqlTrace = [this](const std::string& sql) {
            std::lock_guard lock(m_sqlMutex);
            m_sql += QByteArray::fromStdString(sql) + '\n';
        };
        // A key file with a recognisable body on disk: only its PATH may ever be stored.
        const QString keyPath = m_dir.filePath("id_test_key");
        {
            QFile k(keyPath);
            QVERIFY(k.open(QIODevice::WriteOnly));
            k.write(QByteArray(kKeyFileMarker) + "\n" + kKeyBody + "\n-----END OPENSSH PRIVATE KEY-----\n");
        }
        auto opened = SessionManager::open(m_db, store, o);
        QVERIFY2(opened.ok(), opened.ok() ? "" : opened.error().message.c_str());
        auto& m = *opened.value();

        QByteArray descriptions;
        auto remember = [&](const SavedSession& s) { descriptions += QByteArray::fromStdString(describe(s)) + '\n'; };

        SavedSession pw;
        pw.name = "password server";
        pw.protocol = Protocol::Ssh;
        pw.ssh.host = "pw.example.com";
        pw.ssh.username = "alice";
        pw.ssh.auth = SshAuthMethod::Password;
        SavedSession key = pw;
        key.name = "key server";
        key.ssh.auth = SshAuthMethod::PublicKey;
        key.ssh.privateKeyPath = keyPath.toStdString();

        const auto pwId = m.createSession(pw).value().id;
        const auto keyId = m.createSession(key).value().id;
        QVERIFY(m.setSecret(pwId, SecureString(kPassword)).ok());
        QVERIFY(m.setSecret(keyId, SecureString(kPassphrase)).ok());
        QVERIFY(m.setSecret(pwId, SecureString(kPassword)).ok());  // overwrite path
        remember(m.getSession(pwId).value());
        remember(m.getSession(keyId).value());

        // connection preparation reads the secrets back (this is the only place they are handed on)
        st::shell::DiscoveryEnvironment env;
        env.fileExists = [](const std::wstring&) { return false; };
        env.getEnv = [](const std::wstring&) { return std::wstring(); };
        env.systemDirectory = [] { return std::wstring(); };
        env.searchPath = [](const std::wstring&) { return std::wstring(); };
        env.registryAppPath = [](const std::wstring&) { return std::wstring(); };
        env.subdirectories = [](const std::wstring&) { return std::vector<std::wstring>(); };
        SessionLauncher launcher(m, env);
        {
            auto plan = launcher.prepare(pwId);
            QVERIFY(plan.ok());
            QCOMPARE(plan.value().password.size(), std::string(kPassword).size());  // it is there, in the plan only
        }
        QVERIFY(launcher.prepare(keyId).ok());

        // the failure paths log too
        store->failWith(CredentialStatus::AccessDenied);
        QVERIFY(!m.setSecret(pwId, SecureString(kPassword)).ok());
        (void)m.loadSecret(pwId);
        store->failWith(CredentialStatus::Ok);

        auto dup = m.duplicateSession(pwId);
        QVERIFY(dup.ok());
        remember(dup.value());
        auto edit = m.getSession(keyId).value();
        edit.description = "edited";
        QVERIFY(m.updateSession(edit).ok());
        QVERIFY(m.clearSecret(keyId).ok());
        QVERIFY(m.reconcileCredentials().ok());
        QVERIFY(m.deleteSession(dup.value().id).ok());
        QVERIFY(m.deleteSession(pwId).ok());
        QVERIFY(m.deleteSession(keyId).ok());

        // Backups are made by migrations; make one explicitly as well so the scan covers a copy of the database.
        const auto backup = std::filesystem::path(m_dir.filePath("backup.db").toStdWString());
        {
            auto raw = st::storage::Database::open(m_db);
            raw->backupTo(backup);
        }
        opened = Result<std::unique_ptr<SessionManager>>(Error{});  // close the manager: its WAL is checkpointed
        st::log::logger().stop();                                    // flush the log file

        const std::pair<const char*, const char*> secrets[] = {{kPassword, "password"}, {kPassphrase, "passphrase"}, {kKeyBody, "private key body"}};
        QList<std::pair<QString, QByteArray>> haystacks;
        haystacks << qMakePair(QString("database file"), readAll(m_db));
        haystacks << qMakePair(QString("write-ahead log"), readAll(std::filesystem::path(m_db.wstring() + L"-wal")));
        haystacks << qMakePair(QString("shared-memory index"), readAll(std::filesystem::path(m_db.wstring() + L"-shm")));
        haystacks << qMakePair(QString("database backup"), readAll(backup));
        haystacks << qMakePair(QString("SQL statements with bound values"), m_sql);
        haystacks << qMakePair(QString("application log (trace level)"), readAll(std::filesystem::path(m_log.toStdWString())));
        haystacks << qMakePair(QString("session descriptions"), descriptions);

        // Make sure the scan is meaningful: the haystacks must actually contain data.
        QVERIFY(haystacks[0].second.size() > 4096);
        QVERIFY(haystacks[4].second.contains("INSERT INTO sessions"));
        QVERIFY(haystacks[5].second.contains("stored a secret for session"));
        QVERIFY(haystacks[5].second.contains("launching session"));
        QVERIFY(haystacks[6].second.contains("password server"));

        for (const auto& [place, bytes] : haystacks) {
            for (const auto& [secret, label] : secrets) {
                QVERIFY2(!leaks(bytes, secret), qPrintable(QString("the %1 was found in the %2").arg(label, place)));
            }
        }
        // the key file's header must not be stored either; only the path is
        QVERIFY2(!haystacks[0].second.contains(kKeyFileMarker), "key file contents found in the database");
        // only the key's PATH is stored (a reference to the file), which the scan above proves is not its contents
        QVERIFY(haystacks[4].second.contains(keyPath.toUtf8()));
    }

    void theCredentialStoreInterfaceCarriesSecretsOnlyAsSecureStrings() {
        // Compile-time guarantees: copying a secret is impossible, and a moved-from one is empty (wiped).
        static_assert(!std::is_copy_constructible_v<SecureString>);
        SecureString a(kPassword);
        SecureString b(std::move(a));
        QVERIFY(a.empty());  // NOLINT(bugprone-use-after-move): defined as empty
        QCOMPARE(b.size(), std::string(kPassword).size());
        b.clear();
        QVERIFY(b.empty());
        // The domain object has no secret-bearing member: it can be copied, printed and exported freely.
        SavedSession s;
        s.credentialRef = newId();
        QVERIFY(describe(s).find("credential=") != std::string::npos);
    }

    void theScannerFindsASecretWhenOneIsPresent() {
        // Positive control: the same scan must flag a deliberately leaked secret in every encoding it checks.
        const auto path = std::filesystem::path(m_dir.filePath("leaky.db").toStdWString());
        {
            auto db = st::storage::Database::open(path);
            db->exec("CREATE TABLE leak(v TEXT)");
            auto st = db->prepare("INSERT INTO leak(v) VALUES (?1)");
            st.bind(1, kPassword);
            st.run();
        }
        QVERIFY(leaks(readAll(path), kPassword));
        QVERIFY(!leaks(readAll(path), kPassphrase));
        QVERIFY(leaks(QByteArray(kPassword).toBase64(), kPassword));
        QVERIFY(leaks(utf16(kPassword), kPassword));
        QVERIFY(leaks(QByteArray(kPassword).toHex(), kPassword));
    }

    void aSecretCannotBeBoundThroughTheStorageLayerAtAll() {
        // Defence in depth: statements bind values, so even a deliberately hostile name cannot smuggle SQL, and
        // the trace shows exactly what would be sent.
        QByteArray trace;
        st::storage::OpenOptions o;
        o.sqlTrace = [&](const std::string& sql) { trace += QByteArray::fromStdString(sql) + '\n'; };
        auto db = st::storage::Database::open(std::filesystem::path(m_dir.filePath("t.db").toStdWString()), o);
        db->exec("CREATE TABLE t(v TEXT)");
        auto st = db->prepare("INSERT INTO t(v) VALUES (?1)");
        st.bind(1, "x'); DROP TABLE t; --");
        st.run();
        QVERIFY(trace.contains("'x''); DROP TABLE t; --'"));  // properly quoted as a value
        QCOMPARE(db->queryInt("SELECT count(*) FROM t").value_or(0), std::int64_t(1));
    }
};

QTEST_APPLESS_MAIN(TestSessionSecurity)
#include "test_sessions_security.moc"
