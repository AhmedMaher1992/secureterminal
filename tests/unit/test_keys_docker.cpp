// Phase 12 part 4: generated keys and the authorized_keys upload against a real Linux OpenSSH server (Docker).
// The server's own ssh-keygen must read every generated key (and must not read an encrypted one without the
// passphrase); installing appends exactly one line and keeps every existing byte; login with the new key works.
// Skips itself when Docker is not running.
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

#include "platform/windows/PrivateFile.h"
#include "security/HostKeyStore.h"
#include "sftp_fixture.h"
#include "ssh/AuthorizedKeys.h"
#include "ssh/KeyGen.h"

using namespace sftptest;
using namespace sshtest;
using st::ssh::AuthMethodKind;
using st::ssh::KeyAlgorithm;

namespace {

class PassphraseInteraction : public ScriptedInteraction {
public:
    std::string passphraseValue;
    std::atomic<int> passphrasePrompts{0};
    std::optional<st::security::SecureString> passphrase(const std::string&, std::stop_token) override {
        ++passphrasePrompts;
        return st::security::SecureString(passphraseValue);
    }
};

const char* kPass = "Correct-Horse 7";

}  // namespace

class TestKeysDocker : public QObject {
    Q_OBJECT

    QTemporaryDir m_dir;
    std::optional<KeyPair> m_key;  // the fixture's key (made with ssh-keygen); authorized when the container starts
    DockerSshd m_server;
    int m_counter = 0;

    st::ssh::SshSessionConfig config(const QString& privateKey) const {
        auto c = localConfig(m_server.port(), DockerSshd::userName(), {{AuthMethodKind::PublicKey, privateKey.toStdString()}});
        c.hostKeyPolicy = st::ssh::HostKeyPolicy::AcceptNew;
        c.timeouts.connect = std::chrono::milliseconds(15000);
        return c;
    }
    std::shared_ptr<PassphraseInteraction> interaction(const char* passphrase = nullptr) const {
        auto in = std::make_shared<PassphraseInteraction>();
        in->hostKey = st::ssh::HostKeyDecision::AcceptOnce;
        if (passphrase != nullptr) in->passphraseValue = passphrase;
        return in;
    }
    /// Generates a key and writes it like the dialog does (private user-only, public next to it).
    struct Made {
        QString privatePath;
        std::string publicLine;
        std::string fingerprint;
        std::string privateText;  // test only: to copy it into the container
    };
    Made makeKey(KeyAlgorithm algorithm, const char* passphrase) {
        st::ssh::KeyGenRequest r;
        r.algorithm = algorithm;
        r.comment = "docker-test";
        if (passphrase != nullptr) r.passphrase = st::security::SecureString(passphrase);
        auto g = st::ssh::generateKey(r);
        if (std::holds_alternative<std::string>(g)) qFatal("generateKey: %s", std::get<std::string>(g).c_str());
        auto& k = std::get<st::ssh::GeneratedKey>(g);
        Made m;
        m.privatePath = m_dir.filePath(QStringLiteral("gen_%1").arg(++m_counter));
        m.publicLine = k.publicKey;
        m.fingerprint = k.fingerprint;
        m.privateText = std::string(k.privateKey.view());
        if (st::platform::win::writeNewFile(m.privatePath.toStdWString(), k.privateKey.view(), st::platform::win::NewFileAccess::UserOnly)) {
            qFatal("writeNewFile failed");
        }
        return m;
    }
    /// Bytes of a file in the container (base64 through docker exec, so nothing is lost or converted).
    std::optional<QByteArray> remoteFile(const QString& path) const {
        const auto r = m_server.exec(QStringLiteral("base64 -w0 '%1'").arg(path));
        if (!r.ok()) return std::nullopt;
        return QByteArray::fromBase64(r.out.trimmed());
    }
    bool putRemoteFile(const QString& path, const QByteArray& data, const QString& mode = QStringLiteral("600")) const {
        return m_server.exec(QStringLiteral("printf '%s' '%1' | base64 -d > '%2' && chmod %3 '%2'")
                                 .arg(QString::fromLatin1(data.toBase64()), path, mode)).ok();
    }
    QString authorizedKeys() const { return QStringLiteral("/home/%1/.ssh/authorized_keys").arg(DockerSshd::userName()); }

    std::optional<SftpOperationResult> install(Rig& rig, const std::string& line) {
        return rig.result(rig.service->installPublicKey(line), 60000);
    }
    /// "<cipher> <kdf> <rounds>" of an OpenSSH private key file (the header fields are not encrypted).
    static QString container(const QString& path) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) return {};
        QByteArray b64;
        for (const QByteArray& line : f.readAll().split('\n')) {
            if (!line.startsWith("-----")) b64 += line.trimmed();
        }
        const QByteArray blob = QByteArray::fromBase64(b64);
        int pos = static_cast<int>(qstrlen("openssh-key-v1")) + 1;
        const auto u32 = [&](int at) {
            return at + 4 <= blob.size() ? (static_cast<quint32>(static_cast<uchar>(blob[at])) << 24) | (static_cast<quint32>(static_cast<uchar>(blob[at + 1])) << 16) |
                                               (static_cast<quint32>(static_cast<uchar>(blob[at + 2])) << 8) | static_cast<quint32>(static_cast<uchar>(blob[at + 3]))
                                         : 0u;
        };
        const auto str = [&](QByteArray& out) {
            const quint32 n = u32(pos);
            out = blob.mid(pos + 4, static_cast<int>(n));
            pos += 4 + static_cast<int>(n);
        };
        QByteArray cipher, kdf, options;
        str(cipher);
        str(kdf);
        str(options);
        quint32 rounds = 0;
        if (options.size() >= 8) {
            const quint32 saltLen = (static_cast<quint32>(static_cast<uchar>(options[0])) << 24) | (static_cast<quint32>(static_cast<uchar>(options[1])) << 16) |
                                    (static_cast<quint32>(static_cast<uchar>(options[2])) << 8) | static_cast<quint32>(static_cast<uchar>(options[3]));
            const int at = 4 + static_cast<int>(saltLen);
            if (at + 4 <= options.size()) {
                rounds = (static_cast<quint32>(static_cast<uchar>(options[at])) << 24) | (static_cast<quint32>(static_cast<uchar>(options[at + 1])) << 16) |
                         (static_cast<quint32>(static_cast<uchar>(options[at + 2])) << 8) | static_cast<quint32>(static_cast<uchar>(options[at + 3]));
            }
        }
        return QStringLiteral("%1 %2 %3").arg(QString::fromLatin1(cipher), QString::fromLatin1(kdf)).arg(rounds);
    }
    bool canLogIn(const QString& privatePath, const char* passphrase) {
        Rig rig(config(privatePath), std::make_shared<st::security::InMemoryHostKeyStore>(), interaction(passphrase));
        return rig.ready(60000);
    }

private slots:
    void initTestCase() {
        QString why;
        if (!DockerSshd::available(&why)) QSKIP(qPrintable("Docker OpenSSH tests need Docker: " + why));
        QVERIFY(m_dir.isValid());
        m_key = generateKey(m_dir.path(), QStringLiteral("fixture_ed25519"), QStringLiteral("ed25519"));
        QVERIFY(m_key);
        QVERIFY2(m_server.start(*m_key), "the OpenSSH container did not start");
    }

    void serverKeygenReadsGeneratedKeys_data() {
        QTest::addColumn<int>("algorithm");
        QTest::newRow("Ed25519") << static_cast<int>(KeyAlgorithm::Ed25519);
        QTest::newRow("RSA 3072") << static_cast<int>(KeyAlgorithm::Rsa3072);
        QTest::newRow("RSA 4096") << static_cast<int>(KeyAlgorithm::Rsa4096);
    }
    void serverKeygenReadsGeneratedKeys() {
        QFETCH(int, algorithm);
        const Made m = makeKey(static_cast<KeyAlgorithm>(algorithm), kPass);
        QVERIFY(putRemoteFile(QStringLiteral("/tmp/k"), QByteArray::fromStdString(m.privateText)));
        QVERIFY(putRemoteFile(QStringLiteral("/tmp/k.pub"), QByteArray::fromStdString(m.publicLine + "\n"), QStringLiteral("644")));
        const auto key = st::ssh::parsePublicKeyLine(m.publicLine);
        QVERIFY(key);
        // With the passphrase: the public key ssh-keygen derives is ours.
        auto r = m_server.exec(QStringLiteral("ssh-keygen -y -P '%1' -f /tmp/k").arg(QString::fromLatin1(kPass)));
        QVERIFY2(r.ok(), r.err.constData());
        const QStringList parts = QString::fromUtf8(r.out).trimmed().split(QLatin1Char(' '));
        QVERIFY(parts.size() >= 2);
        QCOMPARE(parts[0].toStdString(), key->type);
        QCOMPARE(parts[1].toStdString(), key->base64);
        // Without it (or with a wrong one) it cannot: the key is really encrypted.
        QVERIFY(!m_server.exec(QStringLiteral("ssh-keygen -y -P '' -f /tmp/k")).ok());
        QVERIFY(!m_server.exec(QStringLiteral("ssh-keygen -y -P 'wrong' -f /tmp/k")).ok());
        // Its fingerprint of the .pub file is the one the dialog shows.
        r = m_server.exec(QStringLiteral("ssh-keygen -l -f /tmp/k.pub"));
        QVERIFY(r.ok());
        QCOMPARE(QString::fromUtf8(r.out).split(QLatin1Char(' ')).value(1).toStdString(), m.fingerprint);
        QVERIFY(m_server.exec(QStringLiteral("rm -f /tmp/k /tmp/k.pub")).ok());
    }

    void unencryptedKeyIsReadWithoutPassphrase() {
        const Made m = makeKey(KeyAlgorithm::Ed25519, nullptr);
        QVERIFY(putRemoteFile(QStringLiteral("/tmp/p"), QByteArray::fromStdString(m.privateText)));
        const auto r = m_server.exec(QStringLiteral("ssh-keygen -y -P '' -f /tmp/p"));
        QVERIFY(r.ok());
        QVERIFY(QString::fromUtf8(r.out).startsWith(QStringLiteral("ssh-ed25519 ")));
        QVERIFY(m_server.exec(QStringLiteral("rm -f /tmp/p")).ok());
    }

    void installAppendsOnceAndLoginWorks() {
        const auto before = remoteFile(authorizedKeys());
        QVERIFY(before && !before->isEmpty() && before->endsWith('\n'));
        const Made m = makeKey(KeyAlgorithm::Ed25519, kPass);
        QVERIFY(!canLogIn(m.privatePath, kPass));  // not authorized yet

        Rig rig(config(m_key->privatePath), std::make_shared<st::security::InMemoryHostKeyStore>(), interaction());
        QVERIFY(rig.ready(60000));
        auto r = install(rig, m.publicLine);
        QVERIFY(r);
        QVERIFY2(!r->error, r->error.message.c_str());
        QVERIFY(!r->alreadyPresent && !r->createdFile && !r->createdDirectory);
        QCOMPARE(QString::fromStdString(r->path.str()), authorizedKeys());
        QCOMPARE(*remoteFile(authorizedKeys()), *before + QByteArray::fromStdString(m.publicLine) + "\n");

        // Again: found, nothing written.
        r = install(rig, m.publicLine);
        QVERIFY(r && !r->error && r->alreadyPresent);
        QCOMPARE(*remoteFile(authorizedKeys()), *before + QByteArray::fromStdString(m.publicLine) + "\n");
        // Same key with another comment: still found.
        auto other = st::ssh::parsePublicKeyLine(m.publicLine);
        other->comment = "renamed";
        r = install(rig, other->text());
        QVERIFY(r && !r->error && r->alreadyPresent);

        QVERIFY(canLogIn(m.privatePath, kPass));
        QVERIFY(!canLogIn(m.privatePath, "not the passphrase"));
        QVERIFY(canLogIn(m_key->privatePath, nullptr));  // the existing key still works
        QCOMPARE(m_server.exec(QStringLiteral("stat -c %a '%1'").arg(authorizedKeys())).out.trimmed(), QByteArray("600"));
    }

    // Phase 13 (rc2 review 2.4): libssh's container (aes128-cbc, bcrypt 16 rounds) is kept; the user guide tells users
    // to run `ssh-keygen -p -a 100 -f <file>`. A key re-encrypted that way still logs in from SecureTerminal.
    void reencryptedKeyStillLogsIn() {
        const QString keygen = keygenPath();
        if (keygen.isEmpty()) QSKIP("ssh-keygen (Windows OpenSSH) not found");
        const Made m = makeKey(KeyAlgorithm::Ed25519, kPass);
        Rig rig(config(m_key->privatePath), std::make_shared<st::security::InMemoryHostKeyStore>(), interaction());
        QVERIFY(rig.ready(60000));
        const auto r = install(rig, m.publicLine);
        QVERIFY(r && !r->error);
        QCOMPARE(container(m.privatePath), QStringLiteral("aes128-cbc bcrypt 16"));
        QProcess p;
        p.start(keygen, {QStringLiteral("-p"), QStringLiteral("-a"), QStringLiteral("100"), QStringLiteral("-f"), QDir::toNativeSeparators(m.privatePath),
                         QStringLiteral("-P"), QString::fromLatin1(kPass), QStringLiteral("-N"), QStringLiteral("New-Passphrase 100")});
        QVERIFY(p.waitForFinished(60000));
        QVERIFY2(p.exitCode() == 0, (p.readAllStandardError() + p.readAllStandardOutput()).constData());
        const QString after = container(m.privatePath);
        qInfo("after ssh-keygen -p -a 100: %s", qPrintable(after));
        QVERIFY(after.endsWith(QStringLiteral(" bcrypt 100")));
        QVERIFY(canLogIn(m.privatePath, "New-Passphrase 100"));
        QVERIFY(!canLogIn(m.privatePath, kPass));
    }

    void keepsAFileWithoutFinalNewlineIntact() {
        // An authorized_keys whose last line has no line ending, CRLF lines and a comment.
        const QByteArray fixture = QStringLiteral("%1 %2 fixture").arg(m_key->type, m_key->base64).toUtf8();
        const QByteArray original = "# kept as it is\r\n\r\n" + fixture;
        QVERIFY(putRemoteFile(authorizedKeys(), original));
        const Made m = makeKey(KeyAlgorithm::Rsa3072, kPass);
        Rig rig(config(m_key->privatePath), std::make_shared<st::security::InMemoryHostKeyStore>(), interaction());
        QVERIFY(rig.ready(60000));
        const auto r = install(rig, m.publicLine);
        QVERIFY(r && !r->error && !r->alreadyPresent);
        QCOMPARE(*remoteFile(authorizedKeys()), original + "\n" + QByteArray::fromStdString(m.publicLine) + "\n");
        QVERIFY(canLogIn(m.privatePath, kPass));
        QVERIFY(canLogIn(m_key->privatePath, nullptr));
    }

    void reportsAWritableFile() {
        const Made m = makeKey(KeyAlgorithm::Ed25519, kPass);
        Rig rig(config(m_key->privatePath), std::make_shared<st::security::InMemoryHostKeyStore>(), interaction());
        QVERIFY(rig.ready(60000));  // before the chmod: sshd (StrictModes) ignores a group-writable file for logins
        QVERIFY(m_server.exec(QStringLiteral("chmod 664 '%1'").arg(authorizedKeys())).ok());
        const auto r = install(rig, m.publicLine);
        QVERIFY(r && !r->error);
        QVERIFY(QString::fromStdString(r->text).contains(QStringLiteral("664")));
        // The permissions are the user's: reported, not changed.
        QCOMPARE(m_server.exec(QStringLiteral("stat -c %a '%1'").arg(authorizedKeys())).out.trimmed(), QByteArray("664"));
        QVERIFY(m_server.exec(QStringLiteral("chmod 600 '%1'").arg(authorizedKeys())).ok());
    }

    void refusesWhatIsNotAFile() {
        Rig rig(config(m_key->privatePath), std::make_shared<st::security::InMemoryHostKeyStore>(), interaction());
        QVERIFY(rig.ready(60000));
        const auto bad = install(rig, "ssh-ed25519 AAAA not-a-key");
        QVERIFY(bad && bad->error.kind == SftpErrorKind::InvalidPath);
        const auto before = remoteFile(authorizedKeys());
        QVERIFY(m_server.exec(QStringLiteral("mv '%1' /tmp/ak && mkdir '%1'").arg(authorizedKeys())).ok());
        const Made m = makeKey(KeyAlgorithm::Ed25519, kPass);
        const auto r = install(rig, m.publicLine);
        QVERIFY(r && r->error);
        QVERIFY(m_server.exec(QStringLiteral("rmdir '%1' && mv /tmp/ak '%1'").arg(authorizedKeys())).ok());
        QCOMPARE(remoteFile(authorizedKeys()), before);
    }

    void createsTheFolderAndFileWhenMissing() {
        Rig rig(config(m_key->privatePath), std::make_shared<st::security::InMemoryHostKeyStore>(), interaction());
        QVERIFY(rig.ready(60000));  // stays logged in while ~/.ssh is removed
        QVERIFY(m_server.exec(QStringLiteral("rm -rf /home/%1/.ssh").arg(DockerSshd::userName())).ok());
        const Made m = makeKey(KeyAlgorithm::Ed25519, kPass);
        const auto r = install(rig, m.publicLine);
        QVERIFY(r);
        QVERIFY2(!r->error, r->error.message.c_str());
        QVERIFY(r->createdDirectory && r->createdFile);
        // Permission bits 700. The container's home folder is setgid (Alpine's adduser), which Linux copies to new
        // subfolders, so the full mode is 2700; that bit is the server's and does not widen access.
        const int dirMode = m_server.exec(QStringLiteral("stat -c %a /home/%1/.ssh").arg(DockerSshd::userName())).out.trimmed().toInt(nullptr, 8);
        QCOMPARE(dirMode & 0777, 0700);
        QCOMPARE(m_server.exec(QStringLiteral("stat -c %a '%1'").arg(authorizedKeys())).out.trimmed(), QByteArray("600"));
        QCOMPARE(*remoteFile(authorizedKeys()), QByteArray::fromStdString(m.publicLine) + "\n");
        QVERIFY(canLogIn(m.privatePath, kPass));
        QVERIFY(!canLogIn(m_key->privatePath, nullptr));  // the old file is gone: only the new key is authorized
    }

    void cleanup() {
        // A failed test must not leave a file sshd refuses (StrictModes) for the next one.
        (void)m_server.exec(QStringLiteral("chmod 600 '%1' 2>/dev/null; true").arg(authorizedKeys()));
    }
    void cleanupTestCase() { m_server.stop(); }
};

QTEST_MAIN(TestKeysDocker)
#include "test_keys_docker.moc"
