// Phase 13 (rc2 review 2.1): the first tab when its shell cannot be started. The real securet.exe is run with
// --smoke-test and a --shell that does not exist: rc2 opened the loopback demo (a canned "$ echo hello") instead. Now the
// tab is a local-shell pane in the Failed state that shows the error and offers other shells. "--shell cmd.exe",
// "powershell.exe" and "pwsh.exe" resolve like "cmd", "powershell" and "pwsh". Each run has its own SECURETERMINAL_HOME;
// the outcome is read from its log.
#include <QDir>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

namespace {

QByteArray runAndReadLog(const QStringList& args, int* exitCode = nullptr) {
    QTemporaryDir home;
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("SECURETERMINAL_HOME"), home.path());
    env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
    env.insert(QStringLiteral("QT_PLUGIN_PATH"), QStringLiteral(ST_QT_PLUGINS));
    p.setProcessEnvironment(env);
    p.start(QStringLiteral(ST_SECURET_EXE), args);
    if (!p.waitForFinished(90000)) {
        p.kill();
        p.waitForFinished(5000);
    }
    if (exitCode != nullptr) *exitCode = p.exitStatus() == QProcess::NormalExit ? p.exitCode() : -1;
    QFile log(home.filePath(QStringLiteral("logs/securet.log")));
    return log.open(QIODevice::ReadOnly) ? log.readAll() : QByteArray();
}

// "launching pane 1 (local shell)" or "(unsaved)" (the loopback demo) and the pane's first status after launching.
QByteArray firstPaneKind(const QByteArray& log) {
    const int i = log.indexOf("launching pane 1 (");
    if (i < 0) return {};
    const int end = log.indexOf(')', i);
    return log.mid(i + 18, end - i - 18);
}

}  // namespace

class StartupTest : public QObject {
    Q_OBJECT
private slots:
    void missingShellShowsTheErrorInsteadOfTheDemo() {
        int code = 0;
        const QByteArray log = runAndReadLog({QStringLiteral("--smoke-test"), QStringLiteral("--shell"), QStringLiteral("C:\\does\\not\\exist\\shell.exe")}, &code);
        QCOMPARE(code, 0);
        QVERIFY2(!log.isEmpty(), "no log");
        QCOMPARE(firstPaneKind(log), QByteArray("local shell"));  // rc2: "unsaved" (the loopback demo)
        QVERIFY(log.contains("pane 1 status Failed"));
        QVERIFY(!log.contains("pane 1 status Running"));
    }

    void exeNamesResolveLikeTheShortNames_data() {
        QTest::addColumn<QString>("longName");
        QTest::addColumn<QString>("shortName");
        QTest::newRow("cmd.exe") << QStringLiteral("cmd.exe") << QStringLiteral("cmd");
        QTest::newRow("powershell.exe") << QStringLiteral("powershell.exe") << QStringLiteral("powershell");
        QTest::newRow("pwsh.exe") << QStringLiteral("pwsh.exe") << QStringLiteral("pwsh");
        QTest::newRow("CMD.EXE") << QStringLiteral("CMD.EXE") << QStringLiteral("cmd");
    }
    void exeNamesResolveLikeTheShortNames() {
        QFETCH(QString, longName);
        QFETCH(QString, shortName);
        const QByteArray a = runAndReadLog({QStringLiteral("--smoke-test"), QStringLiteral("--shell"), longName});
        const QByteArray b = runAndReadLog({QStringLiteral("--smoke-test"), QStringLiteral("--shell"), shortName});
        QCOMPARE(firstPaneKind(a), QByteArray("local shell"));
        QCOMPARE(firstPaneKind(b), QByteArray("local shell"));
        // Installed or not, both names end the same way (pwsh may be missing on this machine: then both fail).
        QCOMPARE(a.contains("requested shell not found") || a.contains("status Failed"), b.contains("requested shell not found") || b.contains("status Failed"));
        QCOMPARE(a.contains("pane 1 status Connecting"), b.contains("pane 1 status Connecting"));
    }
};

QTEST_GUILESS_MAIN(StartupTest)
#include "test_startup.moc"
