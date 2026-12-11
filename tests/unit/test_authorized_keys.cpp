// Phase 12 part 4: public key lines and the append-only plan for ~/.ssh/authorized_keys (pure, no libssh).
#include <QtTest>

#include "security/Sha1.h"
#include "ssh/AuthorizedKeys.h"

using st::ssh::parsePublicKeyLine;
using st::ssh::planAuthorizedKeysAppend;
using st::ssh::PublicKeyLine;

namespace {

/// A syntactically valid key blob of `type` (uint32 length + name + filler), base64 encoded.
std::string blob(const std::string& type, char filler = 'k') {
    std::string raw;
    const auto n = static_cast<std::uint32_t>(type.size());
    raw += static_cast<char>((n >> 24) & 0xff);
    raw += static_cast<char>((n >> 16) & 0xff);
    raw += static_cast<char>((n >> 8) & 0xff);
    raw += static_cast<char>(n & 0xff);
    raw += type;
    raw += std::string(32, filler);
    return st::security::base64Encode(raw);
}

PublicKeyLine key(const std::string& comment = "me@host", char filler = 'k') {
    return PublicKeyLine{"ssh-ed25519", blob("ssh-ed25519", filler), comment};
}

}  // namespace

class TestAuthorizedKeys : public QObject {
    Q_OBJECT
private slots:
    void parsesOrdinaryLines() {
        const std::string b = blob("ssh-ed25519");
        auto k = parsePublicKeyLine("ssh-ed25519 " + b + " alice@laptop\n");
        QVERIFY(k);
        QCOMPARE(k->type, std::string("ssh-ed25519"));
        QCOMPARE(k->base64, b);
        QCOMPARE(k->comment, std::string("alice@laptop"));
        QCOMPARE(k->text(), "ssh-ed25519 " + b + " alice@laptop");
        k = parsePublicKeyLine("  ssh-rsa " + blob("ssh-rsa") + "\r\n");
        QVERIFY(k);
        QVERIFY(k->comment.empty());
        QCOMPARE(k->text(), "ssh-rsa " + blob("ssh-rsa"));
        k = parsePublicKeyLine("ssh-ed25519 " + b + " two words\tand tab");
        QVERIFY(k);
        QCOMPARE(k->comment, std::string("two words and tab"));
    }

    void refusesMalformedLines_data() {
        QTest::addColumn<QByteArray>("line");
        const QByteArray b = QByteArray::fromStdString(blob("ssh-ed25519"));
        QTest::newRow("empty") << QByteArray();
        QTest::newRow("type only") << QByteArray("ssh-ed25519");
        QTest::newRow("unknown type") << ("ssh-foo " + QByteArray::fromStdString(blob("ssh-foo")));
        QTest::newRow("options in front") << ("restrict ssh-ed25519 " + b);
        QTest::newRow("bad base64") << QByteArray("ssh-ed25519 AAAA!!!!");
        QTest::newRow("truncated blob") << QByteArray("ssh-ed25519 AAAA");
        QTest::newRow("type mismatch") << ("ssh-rsa " + b);
        QTest::newRow("second line") << ("ssh-ed25519 " + b + " c\nssh-ed25519 " + b);
        QTest::newRow("NUL") << ("ssh-ed25519 " + b + QByteArray(" c\0d", 4));
        QTest::newRow("escape") << ("ssh-ed25519 " + b + " \x1b]0;title\x07");
        QTest::newRow("too long") << ("ssh-ed25519 " + b + " " + QByteArray(20000, 'x'));
        QTest::newRow("private key") << QByteArray("-----BEGIN OPENSSH PRIVATE KEY-----");
    }
    void refusesMalformedLines() {
        QFETCH(QByteArray, line);
        QVERIFY(!parsePublicKeyLine(std::string_view(line.constData(), static_cast<std::size_t>(line.size()))));
    }

    void createsContentForAnEmptyFile() {
        const auto plan = planAuthorizedKeysAppend({}, key());
        QVERIFY(!plan.alreadyPresent);
        QCOMPARE(plan.append, key().text() + "\n");
    }

    void appendsAfterExistingLines() {
        const std::string existing = "# my keys\nssh-rsa " + blob("ssh-rsa") + " old\n";
        const auto plan = planAuthorizedKeysAppend(existing, key());
        QVERIFY(!plan.alreadyPresent);
        QCOMPARE(plan.append, key().text() + "\n");
    }

    void addsTheMissingLineEndingFirst() {
        const std::string existing = "ssh-rsa " + blob("ssh-rsa") + " no newline";
        const auto plan = planAuthorizedKeysAppend(existing, key());
        QCOMPARE(plan.append, "\n" + key().text() + "\n");
        // CRLF files keep their last line intact too.
        QCOMPARE(planAuthorizedKeysAppend("ssh-rsa " + blob("ssh-rsa") + "\r\n", key()).append, key().text() + "\n");
    }

    void findsTheKeyWhateverItsCommentOrOptions_data() {
        QTest::addColumn<QString>("existing");
        const QString b = QString::fromStdString(blob("ssh-ed25519"));
        QTest::newRow("same line") << QStringLiteral("ssh-ed25519 %1 me@host\n").arg(b);
        QTest::newRow("other comment") << QStringLiteral("ssh-ed25519 %1 another comment\n").arg(b);
        QTest::newRow("no comment, no newline") << QStringLiteral("ssh-ed25519 %1").arg(b);
        QTest::newRow("options") << QStringLiteral("from=\"10.0.0.0/8\",no-pty ssh-ed25519 %1 x\n").arg(b);
        QTest::newRow("quoted option with spaces") << QStringLiteral("command=\"echo a b\" ssh-ed25519 %1\n").arg(b);
        QTest::newRow("CRLF and indent") << QStringLiteral("ssh-rsa AAAA x\r\n   ssh-ed25519 %1 y\r\n").arg(b);
    }
    void findsTheKeyWhateverItsCommentOrOptions() {
        QFETCH(QString, existing);
        const auto plan = planAuthorizedKeysAppend(existing.toStdString(), key());
        QVERIFY(plan.alreadyPresent);
        QVERIFY(plan.append.empty());
    }

    void doesNotMatchCommentsOrOtherKeys() {
        const std::string b = blob("ssh-ed25519");
        // The key only inside a comment line or a quoted option does not authorize it.
        QVERIFY(!planAuthorizedKeysAppend("# ssh-ed25519 " + b + "\n", key()).alreadyPresent);
        QVERIFY(!planAuthorizedKeysAppend("command=\"ssh-ed25519 " + b + "\" ssh-rsa " + blob("ssh-rsa") + "\n", key()).alreadyPresent);
        // A different blob of the same type, and the same blob under another type name, are different keys.
        QVERIFY(!planAuthorizedKeysAppend("ssh-ed25519 " + blob("ssh-ed25519", 'z') + "\n", key()).alreadyPresent);
        QVERIFY(!planAuthorizedKeysAppend("ssh-rsa " + b + "\n", key()).alreadyPresent);
        // A prefix of the blob is not the blob.
        QVERIFY(!planAuthorizedKeysAppend("ssh-ed25519 " + b.substr(0, b.size() - 4) + "\n", key()).alreadyPresent);
    }

    void planOnlyEverAppends() {
        // Whatever the existing bytes are, existing + append starts with existing (byte for byte).
        const std::string samples[] = {"", "\n", "\r\n", "garbage without newline", std::string("\0\x01\xff", 3), "# c\n\n\n"};
        for (const auto& s : samples) {
            const auto plan = planAuthorizedKeysAppend(s, key());
            QVERIFY(!plan.alreadyPresent);
            const std::string after = s + plan.append;
            QVERIFY(after.compare(0, s.size(), s) == 0);
            QVERIFY(after.ends_with(key().text() + "\n"));
            // Appending again finds it.
            QVERIFY(planAuthorizedKeysAppend(after, key()).alreadyPresent);
        }
    }
};

QTEST_GUILESS_MAIN(TestAuthorizedKeys)
#include "test_authorized_keys.moc"
