// Phase 10 part 4: serial ports. The transport is tested against an in-process device with Win32 overlapped semantics
// (serial_double.h): pending reads completed later, partial and pending writes, errors, unplug while idle or busy,
// "port in use", DTR/RTS/break, flow-control settings, bounded shutdown, and in the workspace the reconnect bar after an
// unplug. No real or virtual COM port is used. Port enumeration runs against this machine's real devices.
#include <QApplication>
#include <QElapsedTimer>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QtTest>
#include <filesystem>

#include "app/Settings.h"
#include "conn/SerialPorts.h"
#include "conn/SerialTransport.h"
#include "security/InMemoryCredentialStore.h"
#include "serial_double.h"
#include "sessions/SessionManager.h"
#include "ui/ActiveTerminal.h"
#include "ui/MainWindow.h"
#include "ui/ShortcutRegistry.h"
#include "ui/ReconnectScheduler.h"
#include "ui/WorkspaceController.h"

using namespace st::conn;
using namespace serialtest;
using st::terminal::TransportState;

namespace {

SerialConfig com(const char* name = "COM7") {
    SerialConfig c;
    c.port = name;
    c.baudRate = 115200;
    return c;
}

struct Rig {
    std::shared_ptr<Line> line = std::make_shared<Line>();
    std::unique_ptr<SerialTransport> transport;
    QByteArray received;
    explicit Rig(SerialConfig cfg = com()) {
        auto l = line;
        transport = std::make_unique<SerialTransport>(cfg, [l] { return std::make_unique<FakeSerialPort>(l); });
        QObject::connect(transport.get(), &st::terminal::TerminalTransport::dataReceived, transport.get(),
                         [this](const QByteArray& d) { received += d; });
    }
};

}  // namespace

class TestSerial : public QObject {
    Q_OBJECT
private slots:
    void openErrorsAreReportedClearly() {
        struct Case {
            DWORD code;
            ConnErrorKind kind;
            const char* text;
        };
        for (const Case& c : {Case{ERROR_ACCESS_DENIED, ConnErrorKind::ChannelOpenFailed, "COM7 is in use by another program"},
                              Case{ERROR_FILE_NOT_FOUND, ConnErrorKind::NetworkUnreachable, "COM7 does not exist (is the adapter plugged in?)"},
                              Case{ERROR_INVALID_PARAMETER, ConnErrorKind::InvalidConfiguration, "COM7 does not support these settings"}}) {
            Rig rig;
            rig.line->openError = c.code;
            QSignalSpy failed(rig.transport.get(), &StreamTransport::connectionFailed);
            rig.transport->open();
            QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 5000);
            QCOMPARE(failed.at(0).at(0).toInt(), static_cast<int>(c.kind));
            QVERIFY2(failed.at(0).at(1).toString().startsWith(QString::fromLatin1(c.text)), qPrintable(failed.at(0).at(1).toString()));
        }
        // "In use" and bad settings need the user; a missing port may come back (an adapter plugged in again).
        QVERIFY(!st::ssh::isRetryable(ConnErrorKind::ChannelOpenFailed));
        QVERIFY(!st::ssh::isRetryable(ConnErrorKind::InvalidConfiguration));
        QVERIFY(st::ssh::isRetryable(ConnErrorKind::NetworkUnreachable));
        QVERIFY(st::ssh::isRetryable(ConnErrorKind::ConnectionLost));
    }

    void configurationReachesThePortAndLinesFollowRequests() {
        SerialConfig cfg = com("COM12");
        cfg.dataBits = 7;
        cfg.parity = Parity::Even;
        cfg.stopBits = StopBits::Two;
        cfg.flowControl = FlowControl::XonXoff;
        cfg.dtr = false;
        cfg.rts = true;
        Rig rig(cfg);
        rig.transport->open();
        QTRY_VERIFY_WITH_TIMEOUT(rig.transport->state() == TransportState::Open, 5000);
        {
            std::lock_guard l(rig.line->mutex);
            QVERIFY(rig.line->config.has_value());
            QCOMPARE(rig.line->config->dataBits, 7);
            QVERIFY(rig.line->config->parity == Parity::Even && rig.line->config->stopBits == StopBits::Two);
            QVERIFY(rig.line->config->flowControl == FlowControl::XonXoff);
            QVERIFY(!rig.line->dtr && rig.line->rts);
        }
        rig.transport->setDtr(true);
        rig.transport->setRts(false);
        rig.transport->sendBreak(std::chrono::milliseconds(50));
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            std::lock_guard l(rig.line->mutex);
            return rig.line->dtr && !rig.line->rts && rig.line->breaks == 1;
        }(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(rig.transport->modemLines().has_value(), 3000);
        QVERIFY(rig.transport->modemLines()->cts && rig.transport->modemLines()->dcd);

        // Under RTS/CTS the driver owns RTS: a request to lower it is ignored.
        SerialConfig hw = com("COM13");
        hw.flowControl = FlowControl::RtsCts;
        hw.rts = false;
        Rig hwRig(hw);
        hwRig.transport->open();
        QTRY_VERIFY_WITH_TIMEOUT(hwRig.transport->state() == TransportState::Open, 5000);
        hwRig.transport->setRts(false);
        hwRig.transport->setDtr(false);
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            std::lock_guard l(hwRig.line->mutex);
            return !hwRig.line->dtr;
        }(), 5000);
        std::lock_guard l(hwRig.line->mutex);
        QVERIFY(hwRig.line->rts);
    }

    // Data arrives in random bursts while a read is pending most of the time; everything comes out once and in order.
    void pendingReadsDeliverEverythingInOrder() {
        Rig rig;
        rig.transport->open();
        QTRY_VERIFY_WITH_TIMEOUT(rig.transport->state() == TransportState::Open, 5000);
        QByteArray expected;
        QRandomGenerator rng(4242);
        for (int i = 0; i < 400; ++i) {
            QByteArray chunk(rng.bounded(1, 20000), '\0');
            for (auto& b : chunk) b = static_cast<char>(rng.bounded(256));
            expected += chunk;
            rig.line->deviceSends(chunk.toStdString());
            if (i % 50 == 0) QTest::qWait(5);
        }
        QTRY_COMPARE_WITH_TIMEOUT(rig.received.size(), expected.size(), 30000);
        QVERIFY(rig.received == expected);
    }

    // The port takes at most 7 bytes per write and completes each write later: a 100 KB paste still arrives intact.
    void partialAndPendingWritesAreContinued() {
        Rig rig;
        rig.line->maxWriteChunk = 7;
        rig.line->writesPend = true;
        rig.line->writeDelay = std::chrono::milliseconds(0);
        rig.transport->open();
        QTRY_VERIFY_WITH_TIMEOUT(rig.transport->state() == TransportState::Open, 5000);
        QByteArray paste;
        for (int i = 0; i < 100 * 1024; ++i) paste += static_cast<char>('a' + i % 26);
        rig.transport->write(paste);
        QTRY_COMPARE_WITH_TIMEOUT(static_cast<qsizetype>(rig.line->written().size()), paste.size(), 60000);
        QVERIFY(QByteArray::fromStdString(rig.line->written()) == paste);
    }

    void aFailingReadEndsTheConnectionAfterDeliveringWhatCameBefore() {
        Rig rig;
        rig.transport->open();
        QTRY_VERIFY_WITH_TIMEOUT(rig.transport->state() == TransportState::Open, 5000);
        rig.line->deviceSends("last words");
        QTRY_COMPARE_WITH_TIMEOUT(rig.received, QByteArray("last words"), 5000);
        QSignalSpy failed(rig.transport.get(), &StreamTransport::connectionFailed);
        {
            std::lock_guard l(rig.line->mutex);
            rig.line->failNextRead = ERROR_GEN_FAILURE;
        }
        rig.line->changed.notify_all();
        QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 5000);
        QCOMPARE(failed.at(0).at(0).toInt(), static_cast<int>(ConnErrorKind::ConnectionLost));
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            std::lock_guard l(rig.line->mutex);
            return !rig.line->open;
        }(), 3000);
    }

    // Unplugged while idle (nothing pending fails): the presence check notices within about a second.
    void unplugWhileIdleIsDetected() {
        Rig rig;
        rig.transport->open();
        QTRY_VERIFY_WITH_TIMEOUT(rig.transport->state() == TransportState::Open, 5000);
        QSignalSpy failed(rig.transport.get(), &StreamTransport::connectionFailed);
        QElapsedTimer t;
        t.start();
        {
            std::lock_guard l(rig.line->mutex);
            rig.line->unplugged = true;  // no notify: nothing pending sees it
            rig.line->neverCompleteReads = true;
        }
        QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 5000);
        qInfo() << "idle unplug detected after" << t.elapsed() << "ms";
        QVERIFY(t.elapsed() < 2500);
        QCOMPARE(failed.at(0).at(0).toInt(), static_cast<int>(ConnErrorKind::ConnectionLost));
        QVERIFY(failed.at(0).at(1).toString().contains("removed"));
    }

    // close() with a read that never completes: the worker cancels it and stops promptly.
    void shutdownIsBoundedWithAStuckRead() {
        Rig rig;
        rig.line->neverCompleteReads = true;
        rig.transport->open();
        QTRY_VERIFY_WITH_TIMEOUT(rig.transport->state() == TransportState::Open, 5000);
        QTest::qWait(100);
        QElapsedTimer t;
        t.start();
        rig.transport->close();
        QVERIFY(rig.transport->waitForStopped(3000));
        qInfo() << "close with a stuck read took" << t.elapsed() << "ms";
        QVERIFY(t.elapsed() < 1000);
        std::lock_guard l(rig.line->mutex);
        QVERIFY(rig.line->cancels >= 1);
        QCOMPARE(rig.line->closes, 1);
    }

    // In the application: a saved serial session with "Ask" shows the reconnect bar after an unplug; after the adapter
    // is back, Reconnect continues in the same pane.
    void unplugShowsTheReconnectBarAndReplugContinues() {
        QTemporaryDir dir;
        auto opened = st::sessions::SessionManager::open(std::filesystem::path(dir.path().toStdWString()) / L"s.db",
                                                         std::make_shared<st::security::InMemoryCredentialStore>());
        QVERIFY(opened.ok());
        auto manager = std::move(opened).value();
        st::sessions::SavedSession s;
        s.name = "console";
        s.protocol = st::sessions::Protocol::Serial;
        s.serial.port = "COM9";
        s.serial.reconnectMode = st::ssh::ReconnectMode::Ask;
        const auto saved = manager->createSession(s).value();
        auto line = std::make_shared<Line>();
        st::ui::WorkspaceController c;
        c.setSessionManager(manager.get());
        c.setSerialPortFactory([line] { return std::make_unique<FakeSerialPort>(line); });
        const auto pane = c.openSaved(QString::fromStdString(saved.id));
        QVERIFY(pane);
        st::ui::ActiveTerminal* t = c.terminal(*pane);
        QTRY_VERIFY_WITH_TIMEOUT(t->status() == st::workspace::PaneStatus::Running, 5000);
        QVERIFY(!t->unencrypted());
        line->deviceSends("boot ok\r\n");
        line->unplug();
        QTRY_VERIFY_WITH_TIMEOUT(c.reconnectScheduler(*pane) != nullptr &&
                                     c.reconnectScheduler(*pane)->phase() == st::ui::ReconnectScheduler::Phase::Asking,
                                 5000);
        QVERIFY(t->lastMessage().contains("removed"));
        line->replug();
        c.reconnectScheduler(*pane)->reconnectNow();
        QTRY_VERIFY_WITH_TIMEOUT(t->status() == st::workspace::PaneStatus::Running, 5000);
        QCOMPARE(c.terminal(*pane), t);  // same pane, screen kept
        {
            std::lock_guard l(line->mutex);
            QCOMPARE(line->opens, 2);
        }
        c.shutdown();
        c.destroyAllTerminals();
    }

    // The Terminal > Serial Line actions (also in the command palette) act on the active serial pane only.
    void serialLineActionsInTheMainWindow() {
        QTemporaryDir dir;
        st::app::Settings settings(dir.filePath("settings.ini"));
        st::ui::MainWindow w(settings);
        w.controller().setDataDirectory(dir.path());
        auto line = std::make_shared<Line>();
        w.controller().setSerialPortFactory([line] { return std::make_unique<FakeSerialPort>(line); });
        w.show();
        QVERIFY(QTest::qWaitForWindowExposed(&w));
        w.openLoopbackDemo();
        w.updateActions();
        QVERIFY(!w.action(st::ui::ActionId::SerialToggleDtr)->isEnabled());  // not a serial pane
        SerialConfig cfg = com("COM4");
        cfg.dtr = true;
        cfg.rts = true;
        QVERIFY(w.controller().openSerial(cfg));
        QTRY_VERIFY_WITH_TIMEOUT(w.controller().activeTerminal()->status() == st::workspace::PaneStatus::Running, 5000);
        w.updateActions();
        QVERIFY(w.action(st::ui::ActionId::SerialToggleDtr)->isEnabled());
        QVERIFY(w.action(st::ui::ActionId::SerialToggleDtr)->isChecked());
        w.action(st::ui::ActionId::SerialToggleDtr)->trigger();
        w.action(st::ui::ActionId::SerialSendBreak)->trigger();
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            std::lock_guard l(line->mutex);
            return !line->dtr && line->rts && line->breaks == 1;
        }(), 5000);
        w.updateActions();
        QVERIFY(!w.action(st::ui::ActionId::SerialToggleDtr)->isChecked());
        w.controller().shutdown();
    }

    // Enumeration on this machine. No COM port exists here (no adapter, no virtual driver), so the list may be empty;
    // whatever is listed must be a valid COM name in ascending order.
    void enumerationListsOnlyValidPortsInOrder() {
        QElapsedTimer t;
        t.start();
        const auto ports = enumerateSerialPorts();
        qInfo() << "COM ports on this machine:" << ports.size() << "listed in" << t.elapsed() << "ms";
        int last = 0;
        for (const auto& p : ports) {
            QVERIFY(isValidComPortName(p.name));
            const int n = std::atoi(p.name.c_str() + 3);
            QVERIFY(n > last);
            last = n;
            qInfo() << QString::fromStdString(describe(p));
        }
        QCOMPARE(QString::fromStdString(describe(SerialPortInfo{"COM3", "USB Serial Device (COM3)", "USB\\VID_0403"})),
                 QString("COM3 - USB Serial Device"));
        QCOMPARE(QString::fromStdString(describe(SerialPortInfo{"COM4", "", ""})), QString("COM4"));
    }
};

QTEST_MAIN(TestSerial)
#include "test_serial.moc"
