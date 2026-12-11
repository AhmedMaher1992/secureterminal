#include <QtTest>

#include "common/Redaction.h"

using st::log::redact;

class TestRedaction : public QObject {
    Q_OBJECT
private slots:
    void leavesPlainTextUntouched() {
        QCOMPARE(redact("connected to host example.com port 22"),
                 std::string("connected to host example.com port 22"));
    }

    void masksKeyValueSecrets_data() {
        QTest::addColumn<QString>("input");
        QTest::newRow("equals") << "login password=hunter2 ok";
        QTest::newRow("colon") << "Password: hunter2";
        QTest::newRow("quoted") << "passphrase=\"hunter2 two\"";
        QTest::newRow("token") << "token=hunter2";
    }
    void masksKeyValueSecrets() {
        QFETCH(QString, input);
        const std::string out = redact(input.toStdString());
        QVERIFY2(out.find("hunter2") == std::string::npos, out.c_str());
        QVERIFY(out.find("REDACTED") != std::string::npos);
    }

    // The "key" bodies below are a few invented characters, not key material: only the redaction of the block is tested.
    void masksPrivateKeyBlocks() {
        const std::string pem =
            "key follows -----BEGIN OPENSSH PRIVATE KEY-----\nAAAAB3Nza\nC1rZXk\n"
            "-----END OPENSSH PRIVATE KEY----- done";
        const std::string out = redact(pem);
        QVERIFY(out.find("AAAAB3Nza") == std::string::npos);
        QVERIFY(out.find("done") != std::string::npos);
    }

    void masksTruncatedPrivateKey() {
        const std::string out = redact("-----BEGIN RSA PRIVATE KEY-----\nMIIEow");
        QVERIFY(out.find("MIIEow") == std::string::npos);
    }
};

QTEST_APPLESS_MAIN(TestRedaction)
#include "test_redaction.moc"
