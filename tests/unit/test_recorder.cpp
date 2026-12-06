#include <QtTest>

#include <QFile>
#include <QDir>
#include <QTemporaryDir>

#include <QRegularExpression>
#include <functional>

#include "terminal/LogFileName.h"
#include "terminal/TerminalRecorder.h"
#include "terminal/TerminalSession.h"

using st::terminal::TerminalRecorder;

class TerminalRecorderTest : public QObject {
    Q_OBJECT
private slots:
    void recordsRawBytesAndPauseResume() {
        QTemporaryDir dir(QDir::current().filePath(QStringLiteral("recorder-test-XXXXXX")));
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("session.raw.log"));
        TerminalRecorder recorder;
        QSignalSpy stateSpy(&recorder, &TerminalRecorder::stateChanged);
        QVERIFY(recorder.start(path, 1024, 3));
        QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), TerminalRecorder::State::Recording, 3000);
        recorder.append(QByteArray("first\x1b[31m", 10));
        recorder.pause();
        QCOMPARE(recorder.state(), TerminalRecorder::State::Paused);
        recorder.append("discarded while paused");
        recorder.resume();
        recorder.append("second");
        recorder.stop();
        QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), TerminalRecorder::State::Stopped, 3000);
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QByteArray("first\x1b[31msecond", 16));
        QVERIFY(stateSpy.count() >= 4);
    }

    void rotatesWithinConfiguredRetention() {
        QTemporaryDir dir(QDir::current().filePath(QStringLiteral("recorder-test-XXXXXX")));
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("rotate.log"));
        TerminalRecorder recorder;
        QVERIFY(recorder.start(path, 4, 2));
        QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), TerminalRecorder::State::Recording, 3000);
        recorder.append("abcdef");
        recorder.stop();
        QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), TerminalRecorder::State::Stopped, 3000);
        QFile active(path);
        QFile rotated(path + QStringLiteral(".1"));
        QVERIFY(active.open(QIODevice::ReadOnly));
        QVERIFY(rotated.open(QIODevice::ReadOnly));
        QCOMPARE(active.readAll(), QByteArray("ef"));
        QCOMPARE(rotated.readAll(), QByteArray("abcd"));
        QVERIFY(!QFile::exists(path + QStringLiteral(".2")));
    }

    void queueOverflowStopsRecordingExplicitly() {
        QTemporaryDir dir(QDir::current().filePath(QStringLiteral("recorder-test-XXXXXX")));
        QVERIFY(dir.isValid());
        TerminalRecorder recorder;
        QSignalSpy failedSpy(&recorder, &TerminalRecorder::failed);
        QVERIFY(recorder.start(dir.filePath(QStringLiteral("overflow.raw.log"))));
        QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), TerminalRecorder::State::Recording, 3000);
        recorder.append(QByteArray(9 * 1024 * 1024, 'x'));
        QTRY_COMPARE_WITH_TIMEOUT(recorder.state(), TerminalRecorder::State::Failed, 3000);
        QTRY_COMPARE_WITH_TIMEOUT(failedSpy.count(), 1, 3000);
        QVERIFY(recorder.errorString().contains(QStringLiteral("8 MiB")));
        recorder.stop();
    }

    void rejectsInvalidBoundsAndReportsOpenFailure() {
        TerminalRecorder recorder;
        QVERIFY(!recorder.start({}, 10, 2));
        QVERIFY(!recorder.start(QStringLiteral("ignored"), 0, 2));
        QTemporaryDir dir(QDir::current().filePath(QStringLiteral("recorder-test-XXXXXX")));
        QVERIFY(dir.isValid());
        TerminalRecorder failing;
        QSignalSpy failedSpy(&failing, &TerminalRecorder::failed);
        QVERIFY(failing.start(dir.path(), 128, 2));  // A directory cannot be opened as the log file.
        QTRY_COMPARE_WITH_TIMEOUT(failing.state(), TerminalRecorder::State::Failed, 3000);
        QCOMPARE(failedSpy.count(), 1);
        QVERIFY(!failing.errorString().isEmpty());
        failing.stop();
    }

    void terminalSessionRecordsReceivedBytesOnly() {
        QTemporaryDir dir(QDir::current().filePath(QStringLiteral("recorder-test-XXXXXX")));
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("session.raw.log"));
        st::terminal::TerminalSession session;
        QVERIFY(session.startRecording(path));
        QTRY_COMPARE_WITH_TIMEOUT(session.recordingState(), TerminalRecorder::State::Recording, 3000);
        session.feedNow("remote output\r\n");
        session.sendBytes("local password input");
        session.stopRecording();
        QTRY_COMPARE_WITH_TIMEOUT(session.recordingState(), TerminalRecorder::State::Stopped, 3000);
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QByteArray("remote output\r\n"));
    }

    // ---------------------------------------------------------------------- plain-text transcripts (Phase 8b)
    static QByteArray recordPlain(const QString& path, bool timestamps, const std::function<void(st::terminal::TerminalSession&)>& feed,
                                  int cols = 20, int rows = 3) {
        st::terminal::TerminalSession session(st::term::TerminalConfig{cols, rows, 100});
        st::terminal::TerminalSession::RecordingOptions o;
        o.format = st::terminal::TerminalSession::RecordingOptions::Format::PlainText;
        o.timestamps = timestamps;
        if (!session.startRecording(path, o)) return "start failed";
        feed(session);
        session.stopRecording();
        QFile file(path);
        if (!QTest::qWaitFor([&] { return session.recordingState() == TerminalRecorder::State::Stopped; }, 3000)) return "no stop";
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray("unreadable");
    }

    void plainTranscriptHasRenderedLinesWithoutEscapes() {
        QTemporaryDir dir(QDir::current().filePath(QStringLiteral("recorder-test-XXXXXX")));
        const QByteArray text = recordPlain(dir.filePath("t.log"), false, [](auto& s) {
            s.feedNow("\x1b[1;31mred\x1b[0m plain\r\n");
            s.feedNow("abc\x08\x08XY\r\n");          // backspaces are applied, not recorded
            s.feedNow("\x1b]0;title\x07tab\there\r\n");  // the OSC is consumed, the TAB becomes cells
            s.feedNow("last line");                   // still on screen when logging stops
        });
        QCOMPARE(text, QByteArray("red plain\naXY\ntab     here\nlast line\n"));
    }

    void rowsAreLoggedAsFinallyRendered() {
        QTemporaryDir dir(QDir::current().filePath(QStringLiteral("recorder-test-XXXXXX")));
        const QByteArray text = recordPlain(dir.filePath("r.log"), false, [](auto& s) {
            s.feedNow("first\r\nsecond\r\n");
            s.feedNow("\x1b[2Arewritten\r\n\r\n\r\n");  // a program moved the cursor up and replaced a row
        });
        QVERIFY2(text.startsWith("rewritten\n"), text.constData());
        QVERIFY2(!text.contains("first"), text.constData());
    }

    void softWrappedRowsBecomeOneLine() {
        QTemporaryDir dir(QDir::current().filePath(QStringLiteral("recorder-test-XXXXXX")));
        const QByteArray text = recordPlain(dir.filePath("w.log"), false, [](auto& s) {
            s.feedNow("0123456789ABCDEFGHIJklmnop\r\n");  // 26 chars in a 20-column terminal
            s.feedNow("next\r\n\r\n\r\n");
        });
        QCOMPARE(text.split('\n').value(0), QByteArray("0123456789ABCDEFGHIJklmnop"));
        QCOMPARE(text.split('\n').value(1), QByteArray("next"));
    }

    void timestampsPrefixEachLogicalLine() {
        QTemporaryDir dir(QDir::current().filePath(QStringLiteral("recorder-test-XXXXXX")));
        const QByteArray text = recordPlain(dir.filePath("ts.log"), true, [](auto& s) {
            s.feedNow("one\r\ntwo\r\n0123456789ABCDEFGHIJwrapped\r\n\r\n\r\n");
        });
        const QRegularExpression stamp(QStringLiteral("^\\[\\d{4}-\\d{2}-\\d{2} \\d{2}:\\d{2}:\\d{2}\\.\\d{3}\\] "));
        const QList<QByteArray> lines = text.split('\n');
        QVERIFY(lines.size() >= 3);
        for (int i = 0; i < 3; ++i) QVERIFY2(stamp.match(QString::fromUtf8(lines[i])).hasMatch(), lines[i].constData());
        QVERIFY(lines[0].endsWith("] one"));
        QVERIFY(lines[2].endsWith("] 0123456789ABCDEFGHIJwrapped"));  // one stamp for the whole wrapped line
        QCOMPARE(text.count("] "), 3);
    }

    void fullScreenProgramsAreNotTranscribed() {
        QTemporaryDir dir(QDir::current().filePath(QStringLiteral("recorder-test-XXXXXX")));
        const QByteArray text = recordPlain(dir.filePath("alt.log"), false, [](auto& s) {
            s.feedNow("before\r\n");
            s.feedNow("\x1b[?1049h");
            for (int i = 0; i < 10; ++i) s.feedNow("editor screen line\r\n");
            s.feedNow("\x1b[?1049lafter\r\n\r\n\r\n");
        });
        QVERIFY2(!text.contains("editor screen line"), text.constData());
        QVERIFY(text.contains("before\n"));
        QVERIFY(text.contains("after\n"));
    }

    void plainModeDoesNotWriteRawBytes() {
        QTemporaryDir dir(QDir::current().filePath(QStringLiteral("recorder-test-XXXXXX")));
        const QByteArray text = recordPlain(dir.filePath("p.log"), false, [](auto& s) { s.feedNow("\x1b[31mx\x1b[0m\r\n"); });
        QCOMPARE(text, QByteArray("x\n"));
    }

    void logFileNameTemplateExpandsAndIsSanitised() {
        const QDateTime when(QDate(2026, 12, 6), QTime(9, 5, 3));
        QCOMPARE(st::terminal::expandLogFileName("%S_%Y%M%D-%h%m%s.log", "db01.example.com", "prod db", when),
                 QString("prod_db_20261206-090503.log"));
        QCOMPARE(st::terminal::expandLogFileName("%H.log", "::1", "x", when), QString("_1.log"));
        // Hostile names cannot escape the folder or form reserved names.
        const QString evil = st::terminal::expandLogFileName("%S-%H.txt", "..\\..\\Windows", "../../etc/passwd", when);
        QVERIFY(!evil.contains('/') && !evil.contains('\\') && !evil.contains(':') && !evil.startsWith('.'));
        QCOMPARE(st::terminal::expandLogFileName("100%% %Q", "h", "s", when), QString("100% %Q"));
        QCOMPARE(st::terminal::expandLogFileName("%S", "h", "", when), QString("session"));
    }

    void uniqueLogPathNeverOverwrites() {
        QTemporaryDir dir(QDir::current().filePath(QStringLiteral("recorder-test-XXXXXX")));
        const QString first = st::terminal::uniqueLogPath(dir.path(), "a.log");
        QCOMPARE(QFileInfo(first).fileName(), QString("a.log"));
        QFile(first).open(QIODevice::WriteOnly);
        const QString second = st::terminal::uniqueLogPath(dir.path(), "a.log");
        QCOMPARE(QFileInfo(second).fileName(), QString("a-2.log"));
    }
};

QTEST_GUILESS_MAIN(TerminalRecorderTest)
#include "test_recorder.moc"
