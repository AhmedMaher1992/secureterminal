#pragma once
// The scripted named-pipe SSH agent (tests/ssh/fake_agent.py) as a test fixture.

#include <QFile>
#include <QProcess>
#include <QRandomGenerator>
#include <QTemporaryDir>

#include <winsock2.h>
#include <windows.h>

#include "ssh_fixture.h"

namespace agenttest {

class FakeAgent {
public:
    FakeAgent() = default;
    FakeAgent(const FakeAgent&) = delete;
    FakeAgent& operator=(const FakeAgent&) = delete;
    ~FakeAgent() { stop(); }

    /// Starts the agent with the given unencrypted ed25519 keys and mode ("normal", "refuse-sign", "slow:MS",
    /// "disconnect", "garbage"). Returns false when Python with `cryptography` is missing.
    bool start(const QStringList& keyFiles, const QString& mode, const QString& logDir) {
        stop();
        const QString python = sshtest::pythonWithAsyncssh();  // asyncssh implies `cryptography`
        if (python.isEmpty()) return false;
        m_name = QString("securet-test-agent-%1-%2").arg(QCoreApplication::applicationPid()).arg(QRandomGenerator::global()->generate(), 8, 16, QChar('0'));
        m_log = logDir + "/" + m_name + ".log";
        QFile::remove(m_log);
        QStringList args = {QStringLiteral(ST_FAKE_AGENT_SCRIPT), "--pipe", m_name, "--mode", mode, "--log", m_log};
        for (const QString& k : keyFiles) args << "--key" << k;
        m_process.setProcessChannelMode(QProcess::MergedChannels);
        m_process.start(python, args);
        if (!m_process.waitForStarted(10000)) return false;
        m_job.adopt(m_process.processId());
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < 20000) {
            m_process.waitForReadyRead(200);
            m_output += m_process.readAll();
            if (m_output.contains("READY")) return true;
            if (m_process.state() != QProcess::Running) break;
        }
        qWarning() << "fake agent did not start:" << m_output;
        return false;
    }
    void stop() {
        if (m_process.state() != QProcess::NotRunning) {
            m_process.kill();
            m_process.waitForFinished(5000);
        }
        m_job.reset();
    }
    [[nodiscard]] std::string pipePath() const { return "\\\\.\\pipe\\" + m_name.toStdString(); }
    /// Message types that reached the agent, in order.
    [[nodiscard]] std::vector<int> requests() const {
        std::vector<int> out;
        QFile f(m_log);
        if (!f.open(QIODevice::ReadOnly)) return out;
        for (const QByteArray& line : f.readAll().split('\n')) {
            if (!line.trimmed().isEmpty()) out.push_back(line.trimmed().toInt());
        }
        return out;
    }
    [[nodiscard]] bool received(int type) const {
        const auto r = requests();
        return std::find(r.begin(), r.end(), type) != r.end();
    }

private:
    QProcess m_process;
    sshtest::KillOnCloseJob m_job;
    QString m_name;
    QString m_log;
    QByteArray m_output;
};

}  // namespace agenttest
