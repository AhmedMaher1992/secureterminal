// Phase 9 part 3: SSH agent against real Linux OpenSSH in Docker. The client logs in with a key that only the (fake,
// named-pipe) agent holds, and with agent forwarding switched on, the shell in container A uses the forwarded agent to
// log in to container B, which is reachable only from A's network. Requests other than listing and signing are refused
// before they reach the agent. Skips (visibly) without Docker.
#include <QLabel>
#include <QtTest>
#include <filesystem>

#include "agent_fixture.h"
#include "security/InMemoryCredentialStore.h"
#include "sessions/SessionManager.h"
#include "ssh_fixture.h"
#include "terminal/TerminalSession.h"
#include "ui/ActiveTerminal.h"
#include "ui/WorkspaceController.h"
#include "ui/WorkspaceView.h"

using namespace sshtest;
using st::ssh::AuthMethodKind;
using st::ssh::HostKeyPolicy;
namespace ag = st::ssh::agent;

namespace {
const char* kHop =
    "timeout 20 ssh -v -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o BatchMode=yes -o ConnectTimeout=10 "
    // HOP""RC: the shell prints HOPRC, the echoed command line does not contain it (Phase 13: the wait below used to be
    // satisfied by the echo of the command itself).
    "tester@hopb 'echo HOP_$(hostname)_$((20+22))' 2>/tmp/hop.log; echo HOP\"\"RC=$?\r";
}

class TestAgentDocker : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    std::optional<KeyPair> m_agentKey;
    agenttest::FakeAgent m_agent;
    DockerNetwork m_net;
    DockerSshd m_a;       // published; agent forwarding allowed; on m_net as "hopa"
    DockerSshd m_b;       // only on m_net as "hopb"
    DockerSshd m_strict;  // published; AllowAgentForwarding no (the image default)
    QByteArray m_bHost;

    st::ssh::SshSessionConfig agentConfig(quint16 port, bool forward) const {
        auto c = localConfig(port, DockerSshd::userName(), {{AuthMethodKind::Agent, {}}});
        c.hostKeyPolicy = HostKeyPolicy::AcceptNew;
        c.timeouts.connect = std::chrono::milliseconds(15000);
        c.agentSource = {ag::AgentKind::Pipe, m_agent.pipePath()};
        c.forwardAgent = forward;
        return c;
    }

private slots:
    void initTestCase() {
        QString why;
        if (!DockerSshd::available(&why)) QSKIP(qPrintable("Docker agent tests need Docker: " + why));
        if (pythonWithAsyncssh().isEmpty()) QSKIP("Python with asyncssh/cryptography is required for the fake agent");
        QVERIFY(m_dir.isValid());
        m_agentKey = generateKey(m_dir.path(), "agent_only_ed25519", "ed25519");
        QVERIFY(m_agentKey);
        QVERIFY(m_agent.start({m_agentKey->privatePath}, "normal", m_dir.path()));
        QVERIFY(m_net.create());
        m_a.setExtraEnvironment({"ST_ALLOW_AGENT_FORWARDING=1"});
        QVERIFY(m_a.start(*m_agentKey, true, m_net.name(), "hopa"));
        QVERIFY(m_b.start(*m_agentKey, false, m_net.name(), "hopb"));
        QVERIFY(m_strict.start(*m_agentKey));
        m_bHost = m_b.exec("hostname").out.trimmed();
        QVERIFY(!m_bHost.isEmpty());
    }
    void cleanupTestCase() {
        m_a.stop();
        m_b.stop();
        m_strict.stop();
        m_net.remove();
        m_agent.stop();
    }

    void logsInWithAKeyOnlyTheAgentHolds() {
        const auto before = m_agent.requests().size();
        SshRig rig(agentConfig(m_a.port(), false), std::make_shared<st::security::InMemoryHostKeyStore>());
        rig.transport.open();
        QTRY_VERIFY_WITH_TIMEOUT(rig.running() || rig.failed(), 60000);
        QVERIFY2(rig.running(), rig.failure ? rig.failure->describe().c_str() : "not running");
        const auto r = m_agent.requests();
        QVERIFY(r.size() >= before + 2);
        QVERIFY(m_agent.received(11) && m_agent.received(13));
        QVERIFY(docker({"logs", m_a.name()}).err.contains("Accepted publickey for tester"));
    }

    void forwardedAgentHopsToASecondContainer() {
        SshRig rig(agentConfig(m_a.port(), true), std::make_shared<st::security::InMemoryHostKeyStore>());
        bool active = false;
        quint64 requests = 0;
        QObject::connect(&rig.transport, &st::ssh::SshTransport::agentForwardingChanged, &rig.transport,
                         [&](bool a, int, quint64 n) {
                             active = a;
                             requests = std::max(requests, n);
                         });
        rig.transport.open();
        QTRY_VERIFY_WITH_TIMEOUT(rig.running() || rig.failed(), 60000);
        QVERIFY(rig.running());
        QTRY_VERIFY_WITH_TIMEOUT(active, 10000);
        QVERIFY(rig.notices.join("\n").contains("Agent forwarding requested"));
        const auto beforeHop = m_agent.requests().size();
        rig.type(kHop);
        const std::string expected = "HOP_" + m_bHost.toStdString() + "_42";
        QTRY_VERIFY_WITH_TIMEOUT(screenContains(rig.term(), "HOPRC="), 40000);
        QVERIFY2(screenContains(rig.term(), expected), (screenText(rig.term()) + m_a.exec("tail -25 /tmp/hop.log").out.toStdString()).c_str());
        QVERIFY(screenContains(rig.term(), "HOPRC=0"));
        QVERIFY(m_agent.requests().size() > beforeHop);  // B's login was signed by the agent on Windows
        QTRY_VERIFY_WITH_TIMEOUT(requests >= 2, 10000);
        QVERIFY(rig.notices.join("\n").contains("The server is using the forwarded agent"));
        QVERIFY(docker({"logs", m_b.name()}).err.contains("Accepted publickey for tester"));
        // The remote side may list keys but never change the agent: ssh-add -D (remove all) is refused locally.
        rig.type("ssh-add -l | cut -c1-40; ssh-add -D; echo DEL\"\"RC=$?\r");  // see kHop: the echo must not match
        QTRY_VERIFY_WITH_TIMEOUT(screenContains(rig.term(), "DELRC="), 20000);
        QVERIFY(screenContains(rig.term(), "ED25519") || screenContains(rig.term(), "256 SHA256"));
        QVERIFY2(screenContains(rig.term(), "DELRC=1"), screenText(rig.term()).c_str());
        QVERIFY(!m_agent.received(19));  // SSH_AGENTC_REMOVE_ALL_IDENTITIES never reached the agent
        qInfo() << "forwarded agent requests seen by the client:" << requests;
    }

    void withoutTheOptInThereIsNoAgentOnTheServer() {
        SshRig rig(agentConfig(m_a.port(), false), std::make_shared<st::security::InMemoryHostKeyStore>());
        rig.transport.open();
        QTRY_VERIFY_WITH_TIMEOUT(rig.running() || rig.failed(), 60000);
        QVERIFY(rig.running());
        rig.type("echo SOCK=[$SSH_AUTH_SOCK]\r");
        QTRY_VERIFY_WITH_TIMEOUT(screenContains(rig.term(), "SOCK=[]"), 20000);
        rig.type(kHop);
        QTRY_VERIFY_WITH_TIMEOUT(screenContains(rig.term(), "HOPRC="), 30000);
        QVERIFY(!screenContains(rig.term(), "HOPRC=0"));
        QVERIFY2(m_a.exec("cat /tmp/hop.log").out.contains("Permission denied"), m_a.exec("tail -25 /tmp/hop.log").out.constData());
    }

    // libssh sends the forwarding request without asking for a reply, so a refusing server (AllowAgentForwarding no)
    // looks like one that never uses the agent: no SSH_AUTH_SOCK, no agent channel, no "using" notice.
    void serverPolicyCanRefuseForwarding() {
        SshRig rig(agentConfig(m_strict.port(), true), std::make_shared<st::security::InMemoryHostKeyStore>());
        rig.transport.open();
        QTRY_VERIFY_WITH_TIMEOUT(rig.running() || rig.failed(), 60000);
        QVERIFY(rig.running());
        rig.type("echo SOCK=[$SSH_AUTH_SOCK]\r");
        QTRY_VERIFY_WITH_TIMEOUT(screenContains(rig.term(), "SOCK=[]"), 20000);
        QVERIFY(rig.notices.join("\n").contains("Agent forwarding requested"));
        QVERIFY(!rig.notices.join("\n").contains("is using the forwarded agent"));
    }

    void paneShowsTheForwardingIndicator() {
        auto store = std::make_shared<st::security::InMemoryCredentialStore>();
        auto opened = st::sessions::SessionManager::open(std::filesystem::path(m_dir.path().toStdWString()) / L"agent.db", store);
        QVERIFY(opened.ok());
        auto manager = std::move(opened).value();
        st::sessions::SavedSession s;
        s.name = "forwarding";
        s.protocol = st::sessions::Protocol::Ssh;
        s.ssh.host = "127.0.0.1";
        s.ssh.port = m_a.port();
        s.ssh.username = "tester";
        s.ssh.auth = st::sessions::SshAuthMethod::Agent;
        s.ssh.hostKeyPolicy = st::sessions::KnownHostPolicy::AcceptNew;
        s.ssh.forwardAgent = true;
        const auto saved = manager->createSession(s).value();
        qputenv("SECURETERMINAL_AGENT_PIPE", QByteArray::fromStdString(m_agent.pipePath()));
        QTemporaryDir data;
        {
            st::ui::WorkspaceController c;
            c.setSessionManager(manager.get());
            c.setDataDirectory(data.path());
            st::ui::WorkspaceView v(c);
            v.resize(900, 500);
            v.show();
            const auto pane = *c.openSaved(QString::fromStdString(saved.id));
            QTRY_VERIFY_WITH_TIMEOUT(c.terminal(pane)->status() == st::workspace::PaneStatus::Running, 60000);
            QLabel* indicator = v.frameFor(pane)->agentIndicator();
            QTRY_VERIFY_WITH_TIMEOUT(indicator->isVisible(), 10000);
            c.terminal(pane)->session()->sendText(kHop);
            QVERIFY(indicator->text().contains("requested"));
            QTRY_VERIFY_WITH_TIMEOUT(indicator->text().contains("in use") && indicator->text().contains("request(s)"), 30000);
            qInfo() << "indicator:" << indicator->text();
            c.closePane(pane);
            c.shutdown();
            c.destroyAllTerminals();
        }
        qunsetenv("SECURETERMINAL_AGENT_PIPE");
    }
};

QTEST_MAIN(TestAgentDocker)
#include "test_agent_docker.moc"
