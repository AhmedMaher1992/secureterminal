// Phase 12 part 3.1: crash records. The real securet.exe is made to crash with the diagnostics-only switch
// (--diagnostics --crash-test=<kind>) while a loopback terminal shows a marker text. Each crash must leave a minidump
// and a text record in the log folder of its SECURETERMINAL_HOME, end the process (no Windows error dialog: the run
// would hang), and the text record must not contain the terminal's content, the home folder or the user name. The next
// start reports the newest record once. Without --diagnostics the switch is ignored.
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QRandomGenerator>
#include <QSettings>
#include <QTemporaryDir>
#include <QtTest>

namespace {

struct Run {
    int exitCode = 0;
    QProcess::ExitStatus status = QProcess::NormalExit;
    qint64 ms = 0;
};

Run runSecuret(const QString& home, const QStringList& args) {
    QProcess p;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("SECURETERMINAL_HOME"), home);
    env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
    // Only the windows platform plugin is deployed next to securet.exe in the build tree: without this, Qt's "no
    // platform plugin" message box (invisible offscreen) would wait forever.
    env.insert(QStringLiteral("QT_PLUGIN_PATH"), QStringLiteral(ST_QT_PLUGINS));
#if defined(__SANITIZE_ADDRESS__)
    // The ASan build: AddressSanitizer takes access violations before any application handler (it reports them and
    // exits with code 1; measured in Phase 12). Leave them to the crash handler under test. Memory errors are still
    // reported (ASan's own checks do not depend on this option).
    env.insert(QStringLiteral("ASAN_OPTIONS"), QStringLiteral("handle_segv=0"));
#endif
    p.setProcessEnvironment(env);
    QElapsedTimer t;
    t.start();
    p.start(QStringLiteral(ST_SECURET_EXE), args);
    if (!p.waitForFinished(90000)) {
        p.kill();
        p.waitForFinished(5000);
        return {-1, QProcess::CrashExit, t.elapsed()};
    }
    return {p.exitCode(), p.exitStatus(), t.elapsed()};
}

QStringList records(const QString& home, const QString& suffix) {
    return QDir(home + QStringLiteral("/logs")).entryList({QStringLiteral("crash-*.") + suffix}, QDir::Files, QDir::Name);
}

QByteArray readAll(const QString& path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

}  // namespace

class CrashHandlerTest : public QObject {
    Q_OBJECT

private slots:
    void eachKindOfCrashLeavesARecordWithoutTerminalContent_data() {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<QString>("expected");  // in the text record's "kind:" line
        QTest::newRow("access-violation") << "access-violation" << "access violation";
        QTest::newRow("exception") << "exception" << "C++ exception";
        QTest::newRow("abort") << "abort" << "abort()";
        QTest::newRow("purecall") << "purecall" << "pure virtual function call";
    }
    void eachKindOfCrashLeavesARecordWithoutTerminalContent() {
        QFETCH(QString, kind);
        QFETCH(QString, expected);
        QTemporaryDir home;
        QVERIFY(home.isValid());
        const QString marker = QStringLiteral("ST-CRASH-MARKER-%1").arg(QRandomGenerator::global()->generate(), 8, 16, QLatin1Char('0'));
        // The loopback terminal echoes what --send types: the marker is on the screen and in the engine's memory.
        const Run r = runSecuret(home.path(), {QStringLiteral("--diagnostics"), QStringLiteral("--loopback"), QStringLiteral("--send"), marker,
                                               QStringLiteral("--crash-test"), kind});
        qInfo("%s: exit code 0x%08x after %lld ms", qPrintable(kind), static_cast<unsigned>(r.exitCode), r.ms);
        QVERIFY2(r.exitCode != -1, "the process did not end (a Windows error dialog, or the handler hung)");
        QVERIFY(r.exitCode != 0);
        const QStringList txt = records(home.path(), QStringLiteral("txt"));
        const QStringList dmp = records(home.path(), QStringLiteral("dmp"));
        QCOMPARE(txt.size(), 1);
        QCOMPARE(dmp.size(), 1);
        QCOMPARE(QFileInfo(txt.first()).completeBaseName(), QFileInfo(dmp.first()).completeBaseName());
        const QByteArray dump = readAll(home.path() + QStringLiteral("/logs/") + dmp.first());
        QVERIFY2(dump.startsWith("MDMP") && dump.size() > 4096, qPrintable(QString::number(dump.size())));
        const QByteArray text = readAll(home.path() + QStringLiteral("/logs/") + txt.first());
        qInfo("%s", text.constData());
        for (const char* field : {"SecureTerminal crash record", "version: ", "commit: ", "time (UTC): ", "process id: ", "thread id: ", "kind: ",
                                  "exception code: 0x", "address: ", "(written)", "nothing was sent"}) {
            QVERIFY2(text.contains(field), field);
        }
        QVERIFY2(text.contains(("kind: " + expected).toUtf8()) || text.contains(expected.toUtf8()), qPrintable(expected));
        // Nothing of the terminal, no folders, no user name.
        QVERIFY(!text.contains(marker.toUtf8()));
        QVERIFY(!text.contains(QDir::toNativeSeparators(home.path()).toUtf8()));
        QVERIFY(!text.contains(home.path().toUtf8()));
        const QByteArray user = qgetenv("USERNAME");
        if (!user.isEmpty()) QVERIFY2(!text.toLower().contains(user.toLower()), "the user name is in the record");
        // For the report: whether the minidump (thread stacks only) happens to hold the marker.
        qInfo("minidump %lld bytes, marker %s in it", static_cast<long long>(dump.size()),
              dump.contains(marker.toLatin1()) || dump.contains(marker.toUtf8()) ? "found" : "not found");
    }

    // Phase 13 (rc2 review 2.2): a crash on a worker thread, a stack overflow (main and worker thread), and two threads
    // crashing at the same time. Each leaves exactly one record pair naming the kind and whether the crashing thread
    // was the main thread, and the process ends.
    void threadAndStackCrashes_data() {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<QString>("expected");
        QTest::addColumn<QString>("thread");
        QTest::newRow("worker-access-violation") << "worker-access-violation" << "access violation" << "thread: worker";
        QTest::newRow("stack-overflow") << "stack-overflow" << "stack overflow" << "thread: main";
        QTest::newRow("worker-stack-overflow") << "worker-stack-overflow" << "stack overflow" << "thread: worker";
        QTest::newRow("two-threads") << "two-threads" << "access violation" << "thread: worker";
    }
    void threadAndStackCrashes() {
        QFETCH(QString, kind);
        QFETCH(QString, expected);
        QFETCH(QString, thread);
        QTemporaryDir home;
        QVERIFY(home.isValid());
        const Run r = runSecuret(home.path(), {QStringLiteral("--diagnostics"), QStringLiteral("--loopback"), QStringLiteral("--crash-test"), kind});
        qInfo("%s: exit code 0x%08x after %lld ms", qPrintable(kind), static_cast<unsigned>(r.exitCode), r.ms);
        QVERIFY2(r.exitCode != -1, "the process did not end");
        QVERIFY(r.exitCode != 0);
        const QStringList txt = records(home.path(), QStringLiteral("txt"));
        const QStringList dmp = records(home.path(), QStringLiteral("dmp"));
        QCOMPARE(txt.size(), 1);  // two crashing threads: still one record
        QCOMPARE(dmp.size(), 1);
        const QByteArray dump = readAll(home.path() + QStringLiteral("/logs/") + dmp.first());
        QVERIFY2(dump.startsWith("MDMP") && dump.size() > 4096, qPrintable(QString::number(dump.size())));
        const QByteArray text = readAll(home.path() + QStringLiteral("/logs/") + txt.first());
        qInfo("%s", text.constData());
        QVERIFY2(text.contains(expected.toUtf8()), qPrintable(expected));
        QVERIFY2(text.contains(thread.toUtf8()), qPrintable(thread));
        QVERIFY(text.contains("(written)"));
    }

    // Phase 13 (rc2 review 2.2): at start only the newest 10 record pairs are kept; other files are not touched.
    void onlyTheNewestTenRecordsAreKept() {
        QTemporaryDir home;
        QVERIFY(home.isValid());
        const QString logs = home.path() + QStringLiteral("/logs");
        QVERIFY(QDir().mkpath(logs));
        QStringList stems;
        for (int i = 1; i <= 13; ++i) stems << QStringLiteral("crash-202611%1-120000-%2").arg(i, 2, 10, QLatin1Char('0')).arg(1000 + i);
        for (const QString& s : stems) {
            for (const char* ext : {".txt", ".dmp"}) {
                QFile f(logs + QLatin1Char('/') + s + QLatin1String(ext));
                QVERIFY(f.open(QIODevice::WriteOnly));
                f.write("x");
            }
        }
        // A lone .dmp of an old record, and files that only look similar: none of them is a record pair to prune, the
        // lone dump is old and goes with the records older than the newest ten.
        for (const char* other : {"crash-notes.txt", "crash-20261101-120000-1.txt.bak", "securet.log.1", "crash-2026.txt"}) {
            QFile f(logs + QLatin1Char('/') + QLatin1String(other));
            QVERIFY(f.open(QIODevice::WriteOnly));
        }
        QCOMPARE(runSecuret(home.path(), {QStringLiteral("--smoke-test")}).exitCode, 0);
        const QStringList txt = records(home.path(), QStringLiteral("txt"));
        const QStringList dmp = records(home.path(), QStringLiteral("dmp"));
        QStringList keptStems;
        for (const QString& t : txt) {
            if (t != QStringLiteral("crash-notes.txt") && t != QStringLiteral("crash-2026.txt")) keptStems << QFileInfo(t).completeBaseName();
        }
        QCOMPARE(keptStems, stems.mid(3));  // the newest ten
        QCOMPARE(dmp.size(), 10);
        for (const char* other : {"crash-notes.txt", "crash-20261101-120000-1.txt.bak", "securet.log.1", "crash-2026.txt"}) {
            QVERIFY2(QFile::exists(logs + QLatin1Char('/') + QLatin1String(other)), other);
        }
    }

    void theNextStartReportsTheNewestRecordOnce() {
        QTemporaryDir home;
        QVERIFY(home.isValid());
        const Run crash = runSecuret(home.path(), {QStringLiteral("--diagnostics"), QStringLiteral("--loopback"), QStringLiteral("--crash-test"),
                                                   QStringLiteral("access-violation")});
        QVERIFY(crash.exitCode != 0 && crash.exitCode != -1);
        const QStringList txt = records(home.path(), QStringLiteral("txt"));
        QCOMPARE(txt.size(), 1);
        const QString logFile = home.path() + QStringLiteral("/logs/securet.log");
        QCOMPARE(runSecuret(home.path(), {QStringLiteral("--smoke-test")}).exitCode, 0);
        const QByteArray log1 = readAll(logFile);
        QCOMPARE(log1.count("the previous run ended with a crash"), 1);
        QVERIFY(log1.contains(txt.first().toUtf8()));
        QSettings ini(home.path() + QStringLiteral("/config/settings.ini"), QSettings::IniFormat);
        QCOMPARE(ini.value(QStringLiteral("diagnostics/lastCrashRecord")).toString(), txt.first());
        // Reported once: a second start says nothing.
        QCOMPARE(runSecuret(home.path(), {QStringLiteral("--smoke-test")}).exitCode, 0);
        QCOMPARE(readAll(logFile).count("the previous run ended with a crash"), 1);
    }

    void theSwitchNeedsDiagnostics() {
        QTemporaryDir home;
        QVERIFY(home.isValid());
        const Run r = runSecuret(home.path(), {QStringLiteral("--smoke-test"), QStringLiteral("--crash-test"), QStringLiteral("access-violation")});
        QCOMPARE(r.exitCode, 0);
        QVERIFY(records(home.path(), QStringLiteral("txt")).isEmpty());
        QVERIFY(readAll(home.path() + QStringLiteral("/logs/securet.log")).contains("--crash-test is ignored without --diagnostics"));
    }
};

QTEST_GUILESS_MAIN(CrashHandlerTest)
#include "test_crash_handler.moc"
