// Phase 10 part 2: Telnet, serial and raw TCP sessions in the application. Saved and Quick Connect launches through the
// workspace controller, the shared reconnect policy (continuing in the same pane), workspace restore, the session
// editor pages and the Quick Connect protocol selector. Network peers are in-test loopback servers.
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QSpinBox>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QtTest>
#include <filesystem>

#include "conn/StreamTransport.h"
#include "conn_fixture.h"
#include "security/InMemoryCredentialStore.h"
#include "sessions/SessionManager.h"
#include "terminal/TerminalSession.h"
#include "ui/ActiveTerminal.h"
#include "ui/ReconnectScheduler.h"
#include "ui/SessionEditorDialog.h"
#include "ui/SshDialogs.h"
#include "ui/LogonRunner.h"
#include "ui/WorkspaceController.h"
#include "ui/WorkspaceView.h"

using namespace st::ui;
using namespace st::workspace;
using namespace conntest;
using st::sessions::Protocol;
using st::sessions::SavedSession;
using st::sessions::SessionManager;

namespace {

QString screenText(ActiveTerminal* t) {
    QString all;
    const auto& term = t->session()->terminal();
    for (int r = 0; r < term.rows(); ++r) {
        std::string row;
        for (const auto& c : term.screen().row(r).cells) {
            if (!c.isContinuation()) st::term::appendCellText(row, c, term.clusters());
        }
        all += QString::fromStdString(row).trimmed() + QLatin1Char('\n');
    }
    return all;
}

SavedSession rawSaved(const std::string& name, std::uint16_t port) {
    SavedSession s;
    s.name = name;
    s.protocol = Protocol::RawTcp;
    s.raw.host = "127.0.0.1";
    s.raw.port = port;
    s.raw.sendNewline = st::sessions::NewlineMode::CrLf;
    return s;
}

}  // namespace

class ConnUiTest : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    std::shared_ptr<st::security::InMemoryCredentialStore> m_store;
    std::unique_ptr<SessionManager> m_manager;
    int m_counter = 0;

    void configure(WorkspaceController& c) {
        c.setSessionManager(m_manager.get());
        c.setDataDirectory(QDir::tempPath());
        st::ssh::ReconnectSettings timing;
        timing.initialDelay = std::chrono::milliseconds(200);
        timing.maxDelay = std::chrono::milliseconds(1000);
        timing.jitter = 0.0;
        c.setReconnectTiming(timing);
    }

private slots:
    void init() {
        m_store = std::make_shared<st::security::InMemoryCredentialStore>();
        const auto path = std::filesystem::path(m_dir.path().toStdWString()) / (L"c" + std::to_wstring(++m_counter) + L".db");
        auto opened = SessionManager::open(path, m_store);
        QVERIFY2(opened.ok(), opened.ok() ? "" : opened.error().message.c_str());
        m_manager = std::move(opened).value();
    }
    void cleanup() { m_manager.reset(); }

    void savedRawTcpSessionRunsInAPane() {
        MultiPeer peer([](int, auto s, MultiPeer& p) {
            MultiPeer::sendAll(s, "device ready\r\n");
            p.echo(s);
        });
        const auto saved = m_manager->createSession(rawSaved("plc", peer.port())).value();
        WorkspaceController c;
        configure(c);
        const auto pane = c.openSaved(QString::fromStdString(saved.id));
        QVERIFY(pane);
        ActiveTerminal* t = c.terminal(*pane);
        QTRY_VERIFY_WITH_TIMEOUT(t->status() == PaneStatus::Running, 10000);
        QVERIFY(t->unencrypted());
        QTRY_VERIFY_WITH_TIMEOUT(screenText(t).contains("device ready"), 5000);
        c.routeKeyboardInput(*pane, "status\r");
        QTRY_VERIFY_WITH_TIMEOUT(screenText(t).contains("status"), 5000);  // echoed back by the peer
        QCOMPARE(c.workspace().pane(*pane)->kind, PaneKind::Saved);  // the model stores only the saved session id
        c.shutdown();
        c.destroyAllTerminals();
    }

    void quickConnectTelnetAndRawAreUnsavedAndReconnectable() {
        MultiPeer peer([](int, auto s, MultiPeer& p) { p.echo(s); });
        WorkspaceController c;
        configure(c);
        st::conn::RawTcpConfig raw;
        raw.endpoint.host = "127.0.0.1";
        raw.endpoint.port = peer.port();
        const auto pane = c.openRawTcp(raw);
        QVERIFY(pane);
        QCOMPARE(c.workspace().pane(*pane)->kind, PaneKind::Unsaved);
        QTRY_VERIFY_WITH_TIMEOUT(c.terminal(*pane)->status() == PaneStatus::Running, 10000);
        QVERIFY(c.canReconnect(*pane));
        st::conn::TelnetConfig telnet;
        telnet.endpoint.host = "bad host";
        QVERIFY(!c.openTelnet(telnet));  // validated before a pane exists
        QCOMPARE(m_manager->listSessions().value().size(), std::size_t(0));  // Quick Connect stores nothing
        c.shutdown();
        c.destroyAllTerminals();
    }

    // The Phase 9 reconnect policy applies to raw TCP (and Telnet, serial) unchanged: the peer closing on its own is
    // unexpected, the pane reconnects in place (screen kept) and continues.
    void automaticReconnectContinuesInTheSamePane() {
        MultiPeer peer([](int index, auto s, MultiPeer& p) {
            if (index == 0) {
                MultiPeer::sendAll(s, "first connection\r\n");
                std::this_thread::sleep_for(std::chrono::milliseconds(300));
                return;  // closes: an unexpected end for the client
            }
            MultiPeer::sendAll(s, "second connection\r\n");
            p.echo(s);
        });
        SavedSession s = rawSaved("flaky", peer.port());
        s.raw.reconnectMode = st::ssh::ReconnectMode::Automatic;
        s.raw.reconnectMaxAttempts = 3;
        const auto saved = m_manager->createSession(s).value();
        WorkspaceController c;
        configure(c);
        const auto pane = c.openSaved(QString::fromStdString(saved.id));
        ActiveTerminal* t = c.terminal(*pane);
        QTRY_VERIFY_WITH_TIMEOUT(screenText(t).contains("second connection"), 15000);
        QVERIFY(screenText(t).contains("first connection"));  // same terminal: the screen survived
        QCOMPARE(c.terminal(*pane), t);
        QCOMPARE(peer.accepted(), 2);
        QTRY_VERIFY_WITH_TIMEOUT(t->status() == PaneStatus::Running, 5000);
        c.shutdown();
        c.destroyAllTerminals();
    }

    // Closing right after the user's own input (exit, logout) is a normal end: never reconnected.
    void aCloseAfterOwnInputIsNotReconnected() {
        MultiPeer peer([](int, auto s, MultiPeer&) {
            char buffer[64];
            for (int i = 0; i < 2000; ++i) {
                st::ssh::net::IoStatus io = st::ssh::net::IoStatus::Ok;
                const long n = st::ssh::net::recvSome(s, buffer, sizeof buffer, io);
                if (n > 0 || io == st::ssh::net::IoStatus::Closed) return;  // "logout": close at once
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        });
        SavedSession s = rawSaved("logout", peer.port());
        s.raw.reconnectMode = st::ssh::ReconnectMode::Automatic;
        const auto saved = m_manager->createSession(s).value();
        WorkspaceController c;
        configure(c);
        const auto pane = c.openSaved(QString::fromStdString(saved.id));
        QTRY_VERIFY_WITH_TIMEOUT(c.terminal(*pane)->status() == PaneStatus::Running, 10000);
        c.routeKeyboardInput(*pane, "exit\r");
        QTRY_VERIFY_WITH_TIMEOUT(c.terminal(*pane)->status() == PaneStatus::Disconnected, 10000);
        QTest::qWait(1500);
        QCOMPARE(peer.accepted(), 1);
        const ReconnectScheduler* r = c.reconnectScheduler(*pane);
        QVERIFY(r == nullptr || r->phase() == ReconnectScheduler::Phase::Idle);
        c.shutdown();
        c.destroyAllTerminals();
    }

    void workspaceRestoreRelaunchesATelnetPane() {
        MultiPeer peer([](int, auto s, MultiPeer& p) { p.echo(s); });
        SavedSession t;
        t.name = "router";
        t.protocol = Protocol::Telnet;
        t.telnet.host = "127.0.0.1";
        t.telnet.port = peer.port();
        const auto saved = m_manager->createSession(t).value();
        {
            WorkspaceController c;
            configure(c);
            c.openSaved(QString::fromStdString(saved.id));
            QVERIFY(c.saveWorkspace());
            c.shutdown();
            c.destroyAllTerminals();
        }
        WorkspaceController r;
        configure(r);
        const auto report = r.restoreWorkspace();
        QCOMPARE(report.panes, 1);
        QTRY_COMPARE_WITH_TIMEOUT(r.pendingRestoreLaunches(), 0, 10000);
        const PaneId pane = r.workspace().paneOrder(r.workspace().activeTabId()).front();
        QCOMPARE(r.workspace().pane(pane)->savedSessionId, saved.id);
        QTRY_VERIFY_WITH_TIMEOUT(r.terminal(pane)->status() == PaneStatus::Running, 10000);
        QVERIFY(r.terminal(pane)->unencrypted());
        r.shutdown();
        r.destroyAllTerminals();
    }

    // Part 3: a permanent "not encrypted" strip on Telnet and raw TCP panes, never on SSH, local or serial panes.
    void unencryptedPanesShowAPermanentIndicator() {
        MultiPeer peer([](int, auto s, MultiPeer& p) { p.echo(s); });
        SavedSession t;
        t.name = "router";
        t.protocol = Protocol::Telnet;
        t.telnet.host = "127.0.0.1";
        t.telnet.port = peer.port();
        const auto telnet = m_manager->createSession(t).value();
        WorkspaceController c;
        configure(c);
        WorkspaceView view(c);
        view.resize(800, 500);
        view.show();
        const auto pane = c.openSaved(QString::fromStdString(telnet.id));
        QTRY_VERIFY_WITH_TIMEOUT(c.terminal(*pane)->status() == PaneStatus::Running, 10000);
        PaneFrame* frame = view.frameFor(*pane);
        QVERIFY(frame != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(frame->cleartextIndicator()->isVisible(), 5000);
        QVERIFY(frame->cleartextIndicator()->text().contains("Not encrypted"));
        QVERIFY(frame->cleartextIndicator()->text().contains(QString::number(peer.port())));
        const auto local = c.openLoopback(Placement::NewPane);
        QVERIFY(!view.frameFor(*local)->cleartextIndicator()->isVisible());
        st::conn::RawTcpConfig raw;
        raw.endpoint.host = "127.0.0.1";
        raw.endpoint.port = peer.port();
        const auto rawPane = c.openRawTcp(raw, Placement::NewTab);
        QTRY_VERIFY_WITH_TIMEOUT(view.frameFor(*rawPane) && view.frameFor(*rawPane)->cleartextIndicator()->isVisible(), 10000);
        c.shutdown();
        c.destroyAllTerminals();
    }

    // Part 3: no automatic login (only the user's logon actions are sent), and a warning before the saved secret is
    // sent over an unencrypted connection: declining sends nothing, accepting sends it.
    void aSavedSecretOverCleartextNeedsConfirmation() {
        for (const bool accept : {false, true}) {
            std::atomic<int> sawSecret{0};
            QByteArray received;
            std::mutex receivedMutex;
            MultiPeer peer([&](int, auto s, MultiPeer&) {
                MultiPeer::sendAll(s, "login: ");
                QByteArray got;
                char buffer[256];
                for (int i = 0; i < 3000; ++i) {
                    st::ssh::net::IoStatus io = st::ssh::net::IoStatus::Ok;
                    const long n = st::ssh::net::recvSome(s, buffer, sizeof buffer, io);
                    if (io == st::ssh::net::IoStatus::Closed || io == st::ssh::net::IoStatus::Error) break;
                    if (n > 0) {
                        got.append(buffer, n);
                        {
                            std::lock_guard l(receivedMutex);
                            received = got;
                        }
                        if (got.contains("operator\r\n") && !got.contains("Password")) {
                            MultiPeer::sendAll(s, "Password: ");
                            got += "Password";
                        }
                        if (got.contains("Cleartext-Secret-91")) sawSecret = 1;
                    } else {
                        std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    }
                }
            });
            SavedSession s = rawSaved(accept ? "accepts" : "declines", peer.port());
            s.raw.logonActions = {{"login:", false, 5000, st::sessions::LogonSendKind::Text, "operator", true},
                                  {"Password:", false, 5000, st::sessions::LogonSendKind::SavedSecret, "", true}};
            const auto saved = m_manager->createSession(s).value();
            QVERIFY(m_manager->setSecret(saved.id, st::security::SecureString("Cleartext-Secret-91")).ok());
            WorkspaceController c;
            configure(c);
            QStringList asked;
            c.setCleartextSecretConfirmation([&](const QString& session, const QString& connection) {
                asked << session + " | " + connection;
                return accept;
            });
            const auto pane = c.openSaved(QString::fromStdString(saved.id));
            QTRY_VERIFY_WITH_TIMEOUT(c.logonRunner(*pane) != nullptr &&
                                         (c.logonRunner(*pane)->state() == LogonRunner::State::Done ||
                                          c.logonRunner(*pane)->state() == LogonRunner::State::Failed),
                                     15000);
            QCOMPARE(asked.size(), 1);
            QVERIFY(asked[0].contains("Raw TCP to 127.0.0.1"));
            if (accept) {
                QTRY_COMPARE_WITH_TIMEOUT(sawSecret.load(), 1, 5000);
                QVERIFY(c.logonRunner(*pane)->state() == LogonRunner::State::Done);
            } else {
                QTest::qWait(300);
                QCOMPARE(sawSecret.load(), 0);
                QVERIFY(c.logonRunner(*pane)->state() == LogonRunner::State::Failed);
                QVERIFY(c.logonRunner(*pane)->statusText().contains("not sent"));
                std::lock_guard l(receivedMutex);
                QCOMPARE(received, QByteArray("operator\r\n"));  // the first step only: nothing else was typed for the user
            }
            c.shutdown();
            c.destroyAllTerminals();
        }
    }

    void editorHasPagesForTelnetSerialAndRaw() {
        SavedSession draft;
        draft.name = "new";
        draft.protocol = Protocol::Telnet;
        SessionEditorDialog e(*m_manager, draft, true, {});
        e.setWarningConfirmation([](const QString&) { return true; });
        QVERIFY(!e.telnetWarning()->isHidden() || e.telnetWarning()->text().contains("not encrypted"));
        QVERIFY(e.secretEdit()->isEnabled());  // a password for logon actions
        e.telnetHostEdit()->setText("10.1.1.1");
        e.telnetPortSpin()->setValue(2323);
        e.addLogonActionRow("login:", false, 5.0, 0, "admin", true);
        e.addLogonActionRow("Password:", false, 5.0, 1, QString(), true);
        auto s = e.collect();
        QVERIFY(s.protocol == Protocol::Telnet);
        QCOMPARE(QString::fromStdString(s.telnet.host), QString("10.1.1.1"));
        QCOMPARE(s.telnet.port, 2323);
        QCOMPARE(s.telnet.logonActions.size(), std::size_t(2));
        QVERIFY(s.ssh.logonActions.empty());
        QVERIFY(s.telnet.logonActions[1].sendKind == st::sessions::LogonSendKind::SavedSecret);

        e.protocolCombo()->setCurrentIndex(e.protocolCombo()->findData(static_cast<int>(Protocol::Serial)));
        e.serialPortCombo()->setEditText("com5");
        e.serialBaudCombo()->setEditText("57600");
        e.serialParityCombo()->setCurrentIndex(e.serialParityCombo()->findData(static_cast<int>(st::sessions::SerialParity::Odd)));
        e.serialFlowCombo()->setCurrentIndex(e.serialFlowCombo()->findData(static_cast<int>(st::sessions::SerialFlowControl::RtsCts)));
        s = e.collect();
        QVERIFY(s.protocol == Protocol::Serial);
        QCOMPARE(QString::fromStdString(s.serial.port), QString("COM5"));
        QCOMPARE(s.serial.baudRate, 57600);
        QVERIFY(s.serial.parity == st::sessions::SerialParity::Odd);
        QVERIFY(s.serial.flowControl == st::sessions::SerialFlowControl::RtsCts);
        QCOMPARE(s.serial.logonActions.size(), std::size_t(2));  // the table follows the protocol

        e.protocolCombo()->setCurrentIndex(e.protocolCombo()->findData(static_cast<int>(Protocol::RawTcp)));
        e.rawHostEdit()->setText("plc.lan");
        e.rawPortSpin()->setValue(502);
        e.rawEchoCheck()->setChecked(true);
        e.rawNewlineCombo()->setCurrentIndex(e.rawNewlineCombo()->findData(static_cast<int>(st::sessions::NewlineMode::Lf)));
        e.nameEdit()->setText("plc");
        e.accept();
        QCOMPARE(e.result(), int(QDialog::Accepted));
        const auto stored = m_manager->getSession(e.savedId()).value();
        QVERIFY(stored.protocol == Protocol::RawTcp);
        QCOMPARE(stored.raw.port, 502);
        QVERIFY(stored.raw.localEcho && stored.raw.sendNewline == st::sessions::NewlineMode::Lf);
    }

    void quickConnectHasAProtocolSelector() {
        QuickConnectDialog d;
        d.setKind(QuickConnectDialog::Kind::Telnet);
        QCOMPARE(d.portSpin()->value(), 23);
        d.hostEdit()->setText("switch.lan");
        const auto telnet = d.telnetConfig();
        QVERIFY(telnet);
        QCOMPARE(QString::fromStdString(telnet->endpoint.host), QString("switch.lan"));
        QCOMPARE(int(telnet->endpoint.port), 23);
        d.setKind(QuickConnectDialog::Kind::Ssh);
        QCOMPARE(d.portSpin()->value(), 22);
        d.setKind(QuickConnectDialog::Kind::Serial);
        d.serialPortCombo()->setEditText("COM12");
        const auto serial = d.serialConfig();
        QVERIFY(serial);
        QCOMPARE(QString::fromStdString(st::conn::displaySerial(*serial)), QString("COM12 9600 8N1"));
    }
};

QTEST_MAIN(ConnUiTest)
#include "test_conn_ui.moc"
