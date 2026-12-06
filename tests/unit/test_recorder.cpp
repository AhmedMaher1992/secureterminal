#include <QtTest>

#include <QFile>
#include <QDir>
#include <QTemporaryDir>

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
};

QTEST_GUILESS_MAIN(TerminalRecorderTest)
#include "test_recorder.moc"
