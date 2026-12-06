// Opt-in, read-only smoke test against a public SSH/SFTP server.
// Configure with ST_BUILD_PUBLIC_SSH_SMOKE=ON and supply connection details via environment variables.
#include "sftp_fixture.h"

#include <QFile>

using namespace st::ssh;
using namespace st::security;
using namespace st::sftp;
using namespace sftptest;
using namespace sshtest;

namespace {
SshSessionConfig publicConfig() {
    SshSessionConfig config;
    config.host = qEnvironmentVariable("ST_PUBLIC_SFTP_HOST").toStdString();
    config.port = static_cast<std::uint16_t>(qEnvironmentVariableIntValue("ST_PUBLIC_SFTP_PORT"));
    config.username = qEnvironmentVariable("ST_PUBLIC_SFTP_USER").toStdString();
    const QString keyPath = qEnvironmentVariable("ST_PUBLIC_SFTP_KEY");
    config.authMethods = keyPath.isEmpty() ? std::vector<AuthMethod>{{AuthMethodKind::Password, {}}}
                                           : std::vector<AuthMethod>{{AuthMethodKind::PublicKey, keyPath.toStdString()}};
    config.hostKeyPolicy = HostKeyPolicy::AcceptNew;
    config.timeouts.connect = std::chrono::seconds(15);
    config.timeouts.handshake = std::chrono::seconds(20);
    config.timeouts.authentication = std::chrono::seconds(20);
    return config;
}

std::shared_ptr<ScriptedInteraction> publicInteraction() {
    auto result = std::make_shared<ScriptedInteraction>();
    result->hostKey = HostKeyDecision::AcceptOnce;
    result->passwordValue = qEnvironmentVariable("ST_PUBLIC_SFTP_PASSWORD").toStdString();
    return result;
}

bool pumpUntil(const std::function<bool()>& condition, int timeoutMs) {
    QElapsedTimer timer;
    timer.start();
    while (!condition() && timer.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        QThread::msleep(2);
    }
    return condition();
}
}  // namespace

class PublicSftpSmokeTest : public QObject {
    Q_OBJECT
    std::unique_ptr<Rig> m_sftp;
    QString m_resultPath;

    void record(const QString& line) {
        if (m_resultPath.isEmpty()) return;
        QFile f(m_resultPath);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text)) return;
        f.write(line.toUtf8());
        f.write("\n");
    }

private slots:
    void initTestCase() {
        const QStringList required{"ST_PUBLIC_SFTP_HOST", "ST_PUBLIC_SFTP_PORT", "ST_PUBLIC_SFTP_USER"};
        for (const QString& name : required) {
            if (!qEnvironmentVariableIsSet(name.toLatin1().constData())) {
                QSKIP("Set ST_PUBLIC_SFTP_HOST/PORT/USER/PASSWORD to opt in to a public server smoke test");
            }
        }
        if (!qEnvironmentVariableIsSet("ST_PUBLIC_SFTP_KEY") && !qEnvironmentVariableIsSet("ST_PUBLIC_SFTP_PASSWORD")) {
            QSKIP("Set ST_PUBLIC_SFTP_PASSWORD or ST_PUBLIC_SFTP_KEY for authentication");
        }
        qunsetenv("SSH_AUTH_SOCK");
        m_resultPath = qEnvironmentVariable("ST_PUBLIC_SFTP_RESULT_FILE");
        record("host=" + qEnvironmentVariable("ST_PUBLIC_SFTP_HOST"));
        record("port=" + qEnvironmentVariable("ST_PUBLIC_SFTP_PORT"));
        auto config = publicConfig();
        m_sftp = std::make_unique<Rig>(config, std::make_shared<InMemoryHostKeyStore>(), publicInteraction());
        QVERIFY2(m_sftp->ready(45000), "SSH authentication or SFTP subsystem startup failed; inspect the test log");
        record("ssh_authentication=passed");
        record("sftp_subsystem=passed");
    }

    void listsRootWithoutChangingRemoteState() {
        QVERIFY(m_sftp);
        const auto listing = m_sftp->list(SftpPath::root(), 45000);
        QVERIFY2(listing.has_value(), "SFTP root listing timed out or was refused");
        QVERIFY2(!listing->error, qPrintable(QString::fromStdString(listing->error.message + " | " + listing->error.detail)));
        record("root_listing=passed entries=" + QString::number(listing->entries.size()));
        qInfo() << "Read-only listing from" << qEnvironmentVariable("ST_PUBLIC_SFTP_HOST")
                << "returned" << listing->entries.size() << "entries";
        for (const auto& entry : listing->entries) {
            record("entry=" + QString::fromStdString(entry.name));
            qInfo().noquote() << QString::fromStdString(entry.name);
        }
    }

    void optionalTerminalChannel() {
        if (!qEnvironmentVariableIsSet("ST_PUBLIC_SSH_TERMINAL")) QSKIP("Set ST_PUBLIC_SSH_TERMINAL=1 for a server that documents SSH shell support");
        auto config = publicConfig();
        SshRig terminal(config, std::make_shared<InMemoryHostKeyStore>());
        terminal.answers.hostKey = HostKeyDecision::AcceptAndSave;
        terminal.answers.password = qEnvironmentVariable("ST_PUBLIC_SFTP_PASSWORD");
        terminal.transport.open();
        QVERIFY2(pumpUntil([&] { return terminal.running() || terminal.failed(); }, 45000), "SSH terminal did not reach a final connection state");
        QVERIFY2(terminal.running(), qPrintable(terminal.failure ? QString::fromStdString(terminal.failure->describe()) : "SSH terminal did not open"));
        record("ssh_terminal_channel=passed");
        qInfo().noquote() << "SSH terminal channel opened; screen:" << QString::fromStdString(screenText(terminal.session.terminal()));
        terminal.transport.close();
        QVERIFY(pumpUntil([&] { return terminal.closed() || terminal.failed(); }, 10000));
    }
};

QTEST_GUILESS_MAIN(PublicSftpSmokeTest)
#include "test_public_sftp.moc"
