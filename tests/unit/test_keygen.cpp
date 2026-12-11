// Phase 12 part 4: key generation (libssh), the user-only file writer and the Generate SSH Key dialog. No network.
// The Docker test (test_keys_docker) checks the same keys with the server's own OpenSSH tools.
#include <libssh/libssh.h>

#include <QComboBox>
#include <QCheckBox>
#include <QElapsedTimer>
#include <QLabel>
#include <QLineEdit>
#include <QProcess>
#include <QPushButton>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

#include "platform/windows/PrivateFile.h"
#include "ssh/AuthorizedKeys.h"
#include "ssh/KeyGen.h"
#include "ssh/SshConnection.h"
#include "security/InMemoryCredentialStore.h"
#include "sessions/SessionManager.h"
#include "ui/KeyGenDialog.h"

using namespace st::ssh;
using st::platform::win::isUserOnlyFile;
using st::platform::win::NewFileAccess;
using st::platform::win::writeNewFile;

namespace {

GeneratedKey make(KeyAlgorithm a, const char* passphrase, const std::string& comment = "test@host") {
    KeyGenRequest r;
    r.algorithm = a;
    r.comment = comment;
    if (passphrase != nullptr) r.passphrase = st::security::SecureString(passphrase);
    auto g = generateKey(r);
    if (std::holds_alternative<std::string>(g)) qFatal("generateKey failed: %s", std::get<std::string>(g).c_str());
    return std::move(std::get<GeneratedKey>(g));
}

bool imports(const GeneratedKey& k, const char* passphrase) {
    ssh_key key = nullptr;
    const int rc = ssh_pki_import_privkey_base64(k.privateKey.c_str(), passphrase, nullptr, nullptr, &key);
    if (key != nullptr) ssh_key_free(key);
    return rc == SSH_OK;
}

QString windowsKeygen() {
    const QString system = QStringLiteral("C:/Windows/System32/OpenSSH/ssh-keygen.exe");
    if (QFileInfo::exists(system)) return system;
    return QStandardPaths::findExecutable(QStringLiteral("ssh-keygen"));
}

/// Cipher, KDF and bcrypt rounds named in an OpenSSH private key container ("openssh-key-v1").
struct Container {
    QByteArray cipher, kdf;
    quint32 rounds = 0;
};
std::optional<Container> container(std::string_view text) {
    QByteArray body;
    const QList<QByteArray> lines = QByteArray(text.data(), static_cast<qsizetype>(text.size())).split('\n');
    for (const QByteArray& l : lines) {
        if (!l.startsWith("-----")) body += l.trimmed();
    }
    const QByteArray raw = QByteArray::fromBase64(body);
    if (!raw.startsWith(QByteArray("openssh-key-v1\0", 15))) return std::nullopt;
    int pos = 15;
    const auto u32 = [&]() -> quint32 {
        if (pos + 4 > raw.size()) return 0;
        const auto* p = reinterpret_cast<const unsigned char*>(raw.constData() + pos);
        pos += 4;
        return (quint32(p[0]) << 24) | (quint32(p[1]) << 16) | (quint32(p[2]) << 8) | quint32(p[3]);
    };
    const auto str = [&]() {
        const quint32 n = u32();
        const QByteArray s = raw.mid(pos, static_cast<qsizetype>(n));
        pos += static_cast<int>(n);
        return s;
    };
    Container c;
    c.cipher = str();
    c.kdf = str();
    const QByteArray options = str();
    if (c.kdf == "bcrypt" && options.size() >= 8) {
        const auto* p = reinterpret_cast<const unsigned char*>(options.constData() + options.size() - 4);
        c.rounds = (quint32(p[0]) << 24) | (quint32(p[1]) << 16) | (quint32(p[2]) << 8) | quint32(p[3]);
    }
    return c;
}

QByteArray readAll(const QString& path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

}  // namespace

class TestKeyGen : public QObject {
    Q_OBJECT
private slots:
    void ed25519WithPassphraseIsEncryptedOpenSsh() {
        const auto k = make(KeyAlgorithm::Ed25519, "correct horse battery");
        QVERIFY(k.encrypted);
        QVERIFY(k.privateKey.view().starts_with("-----BEGIN OPENSSH PRIVATE KEY-----\n"));
        QVERIFY(k.privateKey.view().find("-----END OPENSSH PRIVATE KEY-----") != std::string_view::npos);
        QCOMPARE(privateKeyTextIsEncrypted(k.privateKey.view()), std::optional<bool>(true));
        QVERIFY(imports(k, "correct horse battery"));
        QVERIFY(!imports(k, "wrong"));
        QVERIFY(!imports(k, nullptr));
        const auto c = container(k.privateKey.view());
        QVERIFY(c);
        qInfo("container: cipher %s, kdf %s, %u rounds", c->cipher.constData(), c->kdf.constData(), c->rounds);
        QVERIFY(c->cipher != "none");
        QCOMPARE(c->kdf, QByteArray("bcrypt"));
        QVERIFY(c->rounds >= 16);
        const auto line = parsePublicKeyLine(k.publicKey);
        QVERIFY(line);
        QCOMPARE(line->type, std::string("ssh-ed25519"));
        QCOMPARE(line->comment, std::string("test@host"));
        QVERIFY(k.fingerprint.starts_with("SHA256:"));
        QCOMPARE(sha256Fingerprint(line->type, line->base64), std::optional<std::string>(k.fingerprint));
    }

    void withoutPassphraseIsPlain() {
        const auto k = make(KeyAlgorithm::Ed25519, nullptr);
        QVERIFY(!k.encrypted);
        QCOMPARE(privateKeyTextIsEncrypted(k.privateKey.view()), std::optional<bool>(false));
        QCOMPARE(container(k.privateKey.view())->cipher, QByteArray("none"));
        QVERIFY(imports(k, nullptr));
    }

    void rsaKeys_data() {
        QTest::addColumn<int>("algorithm");
        QTest::addColumn<int>("minBase64");
        QTest::newRow("RSA 3072") << static_cast<int>(KeyAlgorithm::Rsa3072) << 500;
        QTest::newRow("RSA 4096") << static_cast<int>(KeyAlgorithm::Rsa4096) << 700;
    }
    void rsaKeys() {
        QFETCH(int, algorithm);
        QFETCH(int, minBase64);
        QElapsedTimer t;
        t.start();
        const auto k = make(static_cast<KeyAlgorithm>(algorithm), "rsa pass phrase");
        qInfo("%s generated in %lld ms", displayName(static_cast<KeyAlgorithm>(algorithm)), static_cast<long long>(t.elapsed()));
        QVERIFY(k.encrypted);
        const auto line = parsePublicKeyLine(k.publicKey);
        QVERIFY(line);
        QCOMPARE(line->type, std::string("ssh-rsa"));
        QVERIFY(static_cast<int>(line->base64.size()) > minBase64);
        QVERIFY(imports(k, "rsa pass phrase"));
        QVERIFY(!imports(k, "rsa pass phrasE"));
    }

    void commentIsCleaned() {
        const auto k = make(KeyAlgorithm::Ed25519, nullptr, "  a\x1b]0;x\x07 b\n ");
        const auto line = parsePublicKeyLine(k.publicKey);
        QVERIFY(line);
        QCOMPARE(line->comment, std::string("a]0;x b"));
    }

    void windowsSshKeygenReadsTheKey() {
        const QString keygen = windowsKeygen();
        if (keygen.isEmpty()) QSKIP("no ssh-keygen on this machine (the Docker test checks with the server's ssh-keygen)");
        QTemporaryDir dir;
        const auto k = make(KeyAlgorithm::Ed25519, "win keygen pass");
        const QString path = dir.filePath(QStringLiteral("k"));
        QVERIFY(!writeNewFile(path.toStdWString(), k.privateKey.view(), NewFileAccess::UserOnly));
        QProcess p;
        p.start(keygen, {QStringLiteral("-y"), QStringLiteral("-P"), QStringLiteral("win keygen pass"), QStringLiteral("-f"), path});
        QVERIFY(p.waitForFinished(30000));
        QCOMPARE(p.exitCode(), 0);  // Windows OpenSSH also refuses a key file that others can read: user-only is accepted
        const QStringList parts = QString::fromUtf8(p.readAllStandardOutput()).trimmed().split(QLatin1Char(' '));
        const auto line = parsePublicKeyLine(k.publicKey);
        QVERIFY(parts.size() >= 2);
        QCOMPARE(parts[0].toStdString(), line->type);
        QCOMPARE(parts[1].toStdString(), line->base64);
        p.start(keygen, {QStringLiteral("-y"), QStringLiteral("-P"), QString(), QStringLiteral("-f"), path});
        QVERIFY(p.waitForFinished(30000));
        QVERIFY(p.exitCode() != 0);  // really encrypted
    }

    void newFilesAreUserOnlyAndNeverReplaced() {
        QTemporaryDir dir;
        const std::wstring priv = dir.filePath(QStringLiteral("secret")).toStdWString();
        const std::wstring pub = dir.filePath(QStringLiteral("public")).toStdWString();
        QVERIFY(!writeNewFile(priv, "private bytes", NewFileAccess::UserOnly));
        QVERIFY(!writeNewFile(pub, "public bytes", NewFileAccess::Inherited));
        std::string why;
        QVERIFY2(isUserOnlyFile(priv, &why), why.c_str());
        QVERIFY(!isUserOnlyFile(pub, &why));  // inherits the temporary folder's entries
        const auto again = writeNewFile(priv, "other bytes", NewFileAccess::UserOnly);
        QVERIFY(again);
        QCOMPARE(again->code, 80ul);  // ERROR_FILE_EXISTS
        QCOMPARE(readAll(QString::fromStdWString(priv)), QByteArray("private bytes"));
    }

    void dialogGeneratesAndRefusesExistingFiles() {
        QTemporaryDir dir;
        st::ui::KeyGenDialog dialog({{QStringLiteral("id1"), QStringLiteral("server one")}});
        QStringList reports;
        dialog.hooks().report = [&](const QString&, const QString& text) { reports << text; };
        int confirmations = 0;
        bool confirmAnswer = false;
        dialog.hooks().confirmUnencrypted = [&](const QString&) {
            ++confirmations;
            return confirmAnswer;
        };
        const QString path = QDir::toNativeSeparators(dir.filePath(QStringLiteral("id_ed25519")));
        dialog.pathEdit()->setText(path);
        dialog.commentEdit()->setText(QStringLiteral("dialog@test"));

        // Passphrase rules: required unless declined, must match.
        QVERIFY(!dialog.generate());
        QCOMPARE(reports.size(), 1);
        dialog.passphraseEdit()->setText(QStringLiteral("one passphrase"));
        dialog.confirmEdit()->setText(QStringLiteral("another passphrase"));
        QVERIFY(!dialog.generate());
        QCOMPARE(reports.size(), 2);

        // Declining encryption asks first; "No" writes nothing.
        dialog.noPassphraseBox()->setChecked(true);
        QVERIFY(!dialog.generate());
        QCOMPARE(confirmations, 1);
        QVERIFY(!QFileInfo::exists(path));

        dialog.noPassphraseBox()->setChecked(false);
        dialog.passphraseEdit()->setText(QStringLiteral("dialog pass"));
        dialog.confirmEdit()->setText(QStringLiteral("dialog pass"));
        QSignalSpy done(&dialog, &st::ui::KeyGenDialog::generationFinished);
        QVERIFY(dialog.generate());
        QVERIFY(dialog.passphraseEdit()->text().isEmpty());  // the fields are cleared at once
        QVERIFY(dialog.confirmEdit()->text().isEmpty());
        QVERIFY(dialog.isGenerating());
        QVERIFY(done.wait(60000));
        QVERIFY2(dialog.hasResult(), qPrintable(reports.join(QLatin1Char('\n'))));
        QVERIFY(QFileInfo::exists(path));
        std::string why;
        QVERIFY2(isUserOnlyFile(path.toStdWString(), &why), why.c_str());
        QCOMPARE(readAll(path + QStringLiteral(".pub")), dialog.publicKey().toUtf8() + "\n");
        QVERIFY(readAll(path).startsWith("-----BEGIN OPENSSH PRIVATE KEY-----"));
        // Phase 13 (rc2 review 2.4): the result says how the key file is encrypted and how to strengthen it.
        {
            QString shown;
            for (const auto* l : dialog.findChildren<QLabel*>()) shown += l->text() + QLatin1Char('\n');
            for (const char* needed : {"aes128-cbc", "bcrypt", "16 rounds", "ssh-keygen -p -a 100 -f"}) {
                QVERIFY2(shown.contains(QLatin1String(needed)), qPrintable(QStringLiteral("the result does not say \"%1\":\n%2").arg(QLatin1String(needed), shown)));
            }
        }
        QCOMPARE(privateKeyTextIsEncrypted(readAll(path).toStdString()), std::optional<bool>(true));
        QVERIFY(dialog.publicKey().endsWith(QStringLiteral(" dialog@test")));
        QVERIFY(dialog.fingerprint().startsWith(QStringLiteral("SHA256:")));
        // The next suggestion is a free name.
        QCOMPARE(QDir::fromNativeSeparators(dialog.pathEdit()->text()), dir.filePath(QStringLiteral("id_ed25519_2")));

        // An existing key (or only its .pub) is never replaced.
        const QByteArray before = readAll(path);
        dialog.pathEdit()->setText(path);
        dialog.passphraseEdit()->setText(QStringLiteral("x"));
        dialog.confirmEdit()->setText(QStringLiteral("x"));
        reports.clear();
        QVERIFY(!dialog.generate());
        QCOMPARE(reports.size(), 1);
        QVERIFY(reports[0].contains(QStringLiteral("never replaced")));
        QCOMPARE(readAll(path), before);
        QFile(dir.filePath(QStringLiteral("only_pub.pub"))).open(QIODevice::WriteOnly);
        dialog.pathEdit()->setText(dir.filePath(QStringLiteral("only_pub")));
        QVERIFY(!dialog.generate());
        QVERIFY(!QFileInfo::exists(dir.filePath(QStringLiteral("only_pub"))));

        // Unencrypted after confirming.
        confirmAnswer = true;
        dialog.noPassphraseBox()->setChecked(true);
        const QString plain = dir.filePath(QStringLiteral("plain_key"));
        dialog.pathEdit()->setText(plain);
        QVERIFY(dialog.generate());
        QVERIFY(done.wait(60000));
        QVERIFY(dialog.hasResult());
        QCOMPARE(privateKeyTextIsEncrypted(readAll(plain).toStdString()), std::optional<bool>(false));
        QVERIFY2(isUserOnlyFile(plain.toStdWString(), &why), why.c_str());

        // Install hands over the chosen session, the public key and the private key's path.
        QSignalSpy install(&dialog, &st::ui::KeyGenDialog::installRequested);
        for (auto* b : dialog.findChildren<QPushButton*>()) {
            if (b->text().contains(QStringLiteral("Install"))) b->click();
        }
        QCOMPARE(install.size(), 1);
        QCOMPARE(install[0][0].toString(), QStringLiteral("id1"));
        QCOMPARE(install[0][1].toString(), dialog.publicKey());
        QCOMPARE(QDir::fromNativeSeparators(install[0][2].toString()), QDir::fromNativeSeparators(plain));
    }

    void newKeyReplacesTheSessionsKeyAndItsPassphrase() {
        QTemporaryDir dir;
        auto store = std::make_shared<st::security::InMemoryCredentialStore>();
        auto opened = st::sessions::SessionManager::open(std::filesystem::path(dir.filePath(QStringLiteral("s.db")).toStdWString()), store);
        QVERIFY(opened.ok());
        auto manager = std::move(opened).value();
        // A session with an old key whose passphrase is saved ...
        st::sessions::SavedSession s;
        s.name = "keyed";
        s.protocol = st::sessions::Protocol::Ssh;
        s.ssh.host = "example.test";
        s.ssh.username = "alice";
        s.ssh.auth = st::sessions::SshAuthMethod::PublicKey;
        s.ssh.privateKeyPath = "C:\\keys\\old_key";
        const auto keyed = manager->createSession(s).value();
        QVERIFY(manager->setSecret(keyed.id, st::security::SecureString("old passphrase")).ok());
        QVERIFY(manager->getSession(keyed.id).value().credentialRef.has_value());
        QCOMPARE(st::ui::useKeyForSession(*manager, QString::fromStdString(keyed.id), QStringLiteral("C:/keys/new_key")), QString());
        auto after = manager->getSession(keyed.id).value();
        QCOMPARE(after.ssh.auth, st::sessions::SshAuthMethod::PublicKey);
        QCOMPARE(after.ssh.privateKeyPath, std::string("C:\\keys\\new_key"));
        QVERIFY(!after.credentialRef.has_value());  // the old key's passphrase is not offered to the new key

        // ... and a password session: the password stops being used for it.
        st::sessions::SavedSession p = s;
        p.name = "password";
        p.ssh.auth = st::sessions::SshAuthMethod::Password;
        p.ssh.privateKeyPath.clear();
        const auto pw = manager->createSession(p).value();
        QVERIFY(manager->setSecret(pw.id, st::security::SecureString("pw")).ok());
        QCOMPARE(st::ui::useKeyForSession(*manager, QString::fromStdString(pw.id), QStringLiteral("C:\\keys\\new_key")), QString());
        after = manager->getSession(pw.id).value();
        QCOMPARE(after.ssh.auth, st::sessions::SshAuthMethod::PublicKey);
        QVERIFY(!after.credentialRef.has_value());

        // Not an SSH session, or an unknown id: an error sentence, nothing changed.
        QVERIFY(!st::ui::useKeyForSession(*manager, QStringLiteral("no-such-id"), QStringLiteral("C:\\k")).isEmpty());
    }

    void typeChangeFollowsTheDefaultName() {
        QTemporaryDir dir;
        st::ui::KeyGenDialog dialog({});
        dialog.pathEdit()->setText(QDir::toNativeSeparators(dir.filePath(QStringLiteral("id_ed25519"))));
        dialog.typeBox()->setCurrentIndex(2);  // RSA 4096
        QCOMPARE(QDir::fromNativeSeparators(dialog.pathEdit()->text()), dir.filePath(QStringLiteral("id_rsa")));
        dialog.pathEdit()->setText(dir.filePath(QStringLiteral("my_key")));
        dialog.typeBox()->setCurrentIndex(0);
        QCOMPARE(dialog.pathEdit()->text(), dir.filePath(QStringLiteral("my_key")));  // the user's own name stays
    }
};

QTEST_MAIN(TestKeyGen)
#include "test_keygen.moc"
