#include <QApplication>
#include <QtTest>

#include "ssh/SshTransport.h"
#include "ui/SshDialogs.h"

using namespace st::ssh;
using namespace st::ui;

class TestSshDialogs : public QObject {
    Q_OBJECT
private slots:
    void quickConnectFromUri() {
        QuickConnectDialog d;
        QString error;
        QVERIFY(d.setTarget("ssh://alice@example.com:2222", &error));
        const auto c = d.sessionConfig();
        QVERIFY(c);
        QCOMPARE(QString::fromStdString(c->host), QString("example.com"));
        QCOMPARE(c->port, std::uint16_t(2222));
        QCOMPARE(QString::fromStdString(c->username), QString("alice"));
        QCOMPARE(c->hostKeyPolicy, HostKeyPolicy::Ask);  // the safe default
        QCOMPARE(QString::fromStdString(c->terminalType), QString("xterm-256color"));
        QVERIFY(c->authMethods.size() >= 2);
    }
    void quickConnectRejectsBadUris() {
        QuickConnectDialog d;
        QString error;
        QVERIFY(!d.setTarget("ssh://host/;calc", &error));
        QVERIFY(!error.isEmpty());
        QVERIFY(!d.setTarget("ssh://user:secret@host", &error));
        QVERIFY(!d.setTarget("ssh://host:99999", &error));
    }
    void quickConnectPlainHost() {
        QuickConnectDialog d;
        QVERIFY(d.setTarget("bob@10.0.0.5"));
        const auto c = d.sessionConfig();
        QVERIFY(c);
        QCOMPARE(QString::fromStdString(c->host), QString("10.0.0.5"));
        QCOMPARE(QString::fromStdString(c->username), QString("bob"));
        QCOMPARE(c->port, std::uint16_t(22));
    }
    void newAndChangedHostKeyWarningsAreDistinct() {
        HostKeyPrompt p;
        p.host = "example.com";
        p.port = 22;
        p.keyType = "ssh-ed25519";
        p.sha256 = "SHA256:abcdef";
        p.md5 = "MD5:aa:bb";
        p.status = st::security::HostKeyMatch::Unknown;
        const QString fresh = SshPromptHandler::hostKeyMessage(p);
        QVERIFY(fresh.contains("cannot be established"));
        QVERIFY(fresh.contains("SHA256:abcdef"));
        QVERIFY(!fresh.contains("CHANGED"));

        p.status = st::security::HostKeyMatch::Changed;
        p.storedFingerprints = {"SHA256:oldoldold"};
        const QString changed = SshPromptHandler::hostKeyMessage(p);
        QVERIFY(changed.contains("HAS CHANGED"));
        QVERIFY(changed.contains("man-in-the-middle"));
        QVERIFY(changed.contains("SHA256:oldoldold"));  // what was on record
        QVERIFY(changed.contains("SHA256:abcdef"));     // what the server presents now
    }
};

QTEST_MAIN(TestSshDialogs)
#include "test_sshdialogs.moc"
