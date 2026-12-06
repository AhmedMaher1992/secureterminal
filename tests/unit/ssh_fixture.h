#pragma once

// Shared helpers for the SSH integration tests: key generation with the real ssh-keygen,
// launching the scriptable Python test server and Git for Windows' OpenSSH server (both as
// unprivileged local processes on 127.0.0.1), and a small terminal rig around SshTransport.
// Nothing here contains credentials: keys are generated into a temporary directory per run.

#include <QDir>
#include <QFile>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>
#include <algorithm>
#include <memory>
#include <optional>
#include <thread>

#include "ssh/SshTransport.h"
#include "ssh/net/Net.h"
#include "terminal/TerminalSession.h"

namespace sshtest {

// Terminates a process and its children (a venv python.exe is only a launcher; MSYS sshd forks).
inline void killTree(qint64 pid) {
    QProcess p;
    p.setStandardOutputFile(QProcess::nullDevice());
    p.setStandardErrorFile(QProcess::nullDevice());
    p.start("taskkill", {"/T", "/F", "/PID", QString::number(pid)});
    p.waitForFinished(10000);
}

inline QString firstExisting(const QStringList& candidates) {
    for (const QString& c : candidates) {
        if (!c.isEmpty() && QFileInfo::exists(c)) {
            return c;
        }
    }
    return {};
}

inline QString keygenPath() {
    return firstExisting({qEnvironmentVariable("ST_TEST_SSH_KEYGEN"), "C:/Windows/System32/OpenSSH/ssh-keygen.exe",
                          qEnvironmentVariable("LOCALAPPDATA") + "/Programs/Git/usr/bin/ssh-keygen.exe",
                          "C:/Program Files/Git/usr/bin/ssh-keygen.exe"});
}

inline QString gitSshdPath() {
    return firstExisting({qEnvironmentVariable("ST_TEST_SSHD"), qEnvironmentVariable("LOCALAPPDATA") + "/Programs/Git/usr/bin/sshd.exe",
                          "C:/Program Files/Git/usr/bin/sshd.exe"});
}

// A Python with asyncssh installed (ST_TEST_PYTHON, the local venv, or python on PATH).
inline QString pythonWithAsyncssh() {
    static const QString cached = [] {
        QStringList candidates = {qEnvironmentVariable("ST_TEST_PYTHON"), "D:/toolchain/sshvenv/Scripts/python.exe"};
        const QString onPath = QStandardPaths::findExecutable("python");
        if (!onPath.isEmpty()) {
            candidates << onPath;
        }
        for (const QString& c : candidates) {
            if (c.isEmpty() || !QFileInfo::exists(c)) {
                continue;
            }
            QProcess p;
            p.start(c, {"-c", "import asyncssh"});
            if (p.waitForFinished(15000) && p.exitCode() == 0) {
                return c;
            }
        }
        return QString();
    }();
    return cached;
}

inline QString testServerScript() { return QStringLiteral(ST_SSH_TEST_SERVER_SCRIPT); }

struct KeyPair {
    QString privatePath;
    QString publicPath;
    QString type;    // known_hosts / authorized_keys type token
    QString base64;  // public blob
};

inline std::optional<KeyPair> readPublicKey(const QString& pubPath) {
    QFile f(pubPath);
    if (!f.open(QIODevice::ReadOnly)) {
        return std::nullopt;
    }
    const QStringList parts = QString::fromUtf8(f.readAll()).trimmed().split(' ');
    if (parts.size() < 2) {
        return std::nullopt;
    }
    KeyPair k;
    k.publicPath = pubPath;
    k.privatePath = pubPath.chopped(4);
    k.type = parts[0];
    k.base64 = parts[1];
    return k;
}

// type: "ed25519", "rsa" or "ecdsa". Empty passphrase = unencrypted.
inline std::optional<KeyPair> generateKey(const QString& dir, const QString& name, const QString& type,
                                          const QString& passphrase = {}) {
    const QString keygen = keygenPath();
    if (keygen.isEmpty()) {
        return std::nullopt;
    }
    const QString path = QDir(dir).filePath(name);
    QStringList args = {"-q", "-t", type, "-N", passphrase, "-C", "securet-test", "-f", path};
    if (type == "rsa") {
        args << "-b" << "3072";
    }
    QProcess p;
    p.start(keygen, args);
    if (!p.waitForFinished(60000) || p.exitCode() != 0) {
        return std::nullopt;
    }
    return readPublicKey(path + ".pub");
}

// SHA256 fingerprint as printed by ssh-keygen -lf (independent of the code under test).
inline QString keygenFingerprint(const QString& pubPath) {
    QProcess p;
    p.start(keygenPath(), {"-l", "-f", pubPath});
    if (!p.waitForFinished(15000) || p.exitCode() != 0) {
        return {};
    }
    const QStringList parts = QString::fromUtf8(p.readAllStandardOutput()).trimmed().split(' ');
    return parts.size() >= 2 ? parts[1] : QString();
}

inline bool tcpPortAccepts(quint16 port, int timeoutMs = 400) {
    std::stop_source never;
    st::ssh::net::ConnectOptions o;
    o.host = "127.0.0.1";
    o.port = port;
    o.timeout = std::chrono::milliseconds(timeoutMs);
    return std::holds_alternative<st::ssh::net::UniqueSocket>(st::ssh::net::connectTcp(o, never.get_token()));
}

// The scriptable Python server (tests/ssh/test_server.py).
class PyServer {
public:
    ~PyServer() { stop(); }
    bool start(const QStringList& extraArgs) {
        const QString py = pythonWithAsyncssh();
        if (py.isEmpty()) {
            return false;
        }
        m_process = std::make_unique<QProcess>();
        m_process->setProcessChannelMode(QProcess::MergedChannels);
        m_process->start(py, QStringList{"-u", testServerScript(), "--port", "0"} + extraArgs);
        QElapsedTimer t;
        t.start();
        QByteArray buf;
        while (t.elapsed() < 30000) {
            m_process->waitForReadyRead(200);
            buf += m_process->readAll();
            const int i = buf.indexOf("LISTENING ");
            if (i >= 0 && buf.indexOf('\n', i) > 0) {
                m_port = static_cast<quint16>(buf.mid(i + 10, buf.indexOf('\n', i) - i - 10).trimmed().toUInt());
                return m_port != 0;
            }
            if (m_process->state() == QProcess::NotRunning) {
                break;
            }
        }
        qWarning() << "test server did not start:" << buf;
        return false;
    }
    void stop() {
        if (m_process && m_process->state() != QProcess::NotRunning) {
            // A venv's python.exe is only a launcher: kill the whole tree so no server is left behind.
            killTree(m_process->processId());
            m_process->kill();
            m_process->waitForFinished(5000);
        }
        m_process.reset();
        m_port = 0;
    }
    [[nodiscard]] quint16 port() const { return m_port; }

private:
    std::unique_ptr<QProcess> m_process;
    quint16 m_port = 0;
};

// Git for Windows' OpenSSH server (MSYS) as a real OpenSSH peer: public-key login of the current user
// with the real login shell (bash), real vim/less, etc.
class GitSshd {
public:
    ~GitSshd() { stop(); }

    bool start(const QString& dir, const std::vector<KeyPair>& authorizedKeys) {
        const QString sshd = gitSshdPath();
        if (sshd.isEmpty() || keygenPath().isEmpty()) {
            return false;
        }
        for (const char* type : {"ed25519", "rsa", "ecdsa"}) {
            if (!generateKey(dir, QString("sshd_host_") + type, type)) {
                return false;
            }
        }
        QFile auth(QDir(dir).filePath("authorized_keys"));
        if (!auth.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            return false;
        }
        for (const auto& k : authorizedKeys) {
            auth.write((k.type + " " + k.base64 + " test\n").toUtf8());
        }
        auth.close();

        // MSYS programs want /c/Users/... instead of C:/Users/...
        auto fwd = [](const QString& p) {
            QString s = QDir::fromNativeSeparators(p);
            if (s.size() > 2 && s[1] == QChar(':') && s[2] == QChar('/')) {
                s = QString("/") + s[0].toLower() + s.mid(2);
            }
            return s;
        };
        for (int attempt = 0; attempt < 5; ++attempt) {
            m_port = static_cast<quint16>(20000 + QRandomGenerator::global()->bounded(30000));
            QFile cfg(QDir(dir).filePath("sshd_config"));
            if (!cfg.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                return false;
            }
            QString text;
            text += QString("Port %1\nListenAddress 127.0.0.1\n").arg(m_port);
            for (const char* type : {"ed25519", "rsa", "ecdsa"}) {
                text += QString("HostKey %1\n").arg(fwd(QDir(dir).filePath(QString("sshd_host_") + type)));
            }
            text += QString("AuthorizedKeysFile %1\n").arg(fwd(auth.fileName()));
            text +=
                "PasswordAuthentication no\nKbdInteractiveAuthentication no\nPubkeyAuthentication yes\nStrictModes no\n"
                "PermitTTY yes\nLogLevel VERBOSE\n";
            text += QString("PidFile %1\n").arg(fwd(QDir(dir).filePath("sshd.pid")));
            cfg.write(text.toUtf8());
            cfg.close();

            m_process = std::make_unique<QProcess>();
            m_process->setStandardErrorFile(QDir(dir).filePath("sshd.log"));
            m_process->start(sshd, {"-D", "-e", "-f", fwd(cfg.fileName())});
            adoptIntoJob();
            QElapsedTimer t;
            t.start();
            while (t.elapsed() < 10000 && m_process->state() != QProcess::NotRunning) {
                if (tcpPortAccepts(m_port)) {
                    return true;
                }
                QThread::msleep(100);
            }
            stop();
            QFile log(QDir(dir).filePath("sshd.log"));
            if (log.open(QIODevice::ReadOnly)) {
                qWarning().noquote() << "sshd did not start:\n" << QString::fromUtf8(log.readAll()).right(1500);
            }
        }
        return false;
    }

    void stop() {
        if (m_process && m_process->state() != QProcess::NotRunning) {
            QThread::msleep(800);  // let sshd finish tearing down the login shells of closed sessions first
            killTree(m_process->processId());
            m_process->kill();
            m_process->waitForFinished(5000);
        }
        m_process.reset();
        closeJob();  // kills whatever the sshd sessions left behind (orphaned MSYS shells keep ctest's pipe open)
    }
    [[nodiscard]] quint16 port() const { return m_port; }
    [[nodiscard]] static QString userName() { return qEnvironmentVariable("USERNAME"); }

private:
    // Everything sshd spawns (session sshd, login shells) inherits this kill-on-close job.
    void adoptIntoJob() {
        closeJob();
        m_job = CreateJobObjectW(nullptr, nullptr);
        if (m_job == nullptr || !m_process->waitForStarted(5000)) return;
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(m_job, JobObjectExtendedLimitInformation, &info, sizeof info);
        if (HANDLE h = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE, static_cast<DWORD>(m_process->processId()))) {
            AssignProcessToJobObject(m_job, h);
            CloseHandle(h);
        }
    }
    void closeJob() {
        if (m_job != nullptr) {
            CloseHandle(m_job);
            m_job = nullptr;
        }
    }
    std::unique_ptr<QProcess> m_process;
    HANDLE m_job = nullptr;
    quint16 m_port = 0;
};

// ----------------------------------------------------------------------------------- terminal rig

inline std::string rowText(const st::term::Terminal& t, int row) {
    std::string out;
    for (const st::term::Cell& c : t.screen().row(row).cells) {
        if (!c.isContinuation()) {
            st::term::appendCellText(out, c, t.clusters());
        }
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out;
}

inline std::string screenText(const st::term::Terminal& t) {
    std::string out;
    for (int r = 0; r < t.rows(); ++r) {
        out += rowText(t, r) + "\n";
    }
    return out;
}

inline bool screenContains(const st::term::Terminal& t, const std::string& needle) {
    return screenText(t).find(needle) != std::string::npos;
}

// Scripted answers for the interactive requests of the transport.
struct AutoAnswer {
    st::ssh::HostKeyDecision hostKey = st::ssh::HostKeyDecision::Reject;
    QString password;
    QString passphrase;
    QStringList kbdAnswers;
    bool cancelPassword = false;
    bool cancelPassphrase = false;
    bool ignoreAll = false;  // never answer: simulates a user who walked away

    int hostKeyPrompts = 0;
    int passwordPrompts = 0;
    int passphrasePrompts = 0;
    int kbdPrompts = 0;
    st::ssh::HostKeyPrompt lastHostKeyPrompt;
    QStringList lastKbdPrompts;
    QList<bool> lastKbdEcho;
};

// A terminal session driven by an SSH transport, wired like the application does it.
struct SshRig {
    st::terminal::TerminalSession session;
    st::ssh::SshTransport transport;
    AutoAnswer answers;
    std::optional<st::ssh::SshError> failure;
    int failureKind = 0;
    bool disconnectedSignal = false;
    int exitStatus = -2;
    QStringList notices;
    std::vector<st::ssh::SshState> states;

    SshRig(st::ssh::SshSessionConfig config, std::shared_ptr<st::security::HostKeyStore> store, int cols = 100, int rows = 30,
           int scrollback = 200000)
        : session(st::term::TerminalConfig{cols, rows, static_cast<std::size_t>(scrollback)}),
          transport(prepare(std::move(config), cols, rows), std::move(store)) {
        session.attachTransport(&transport);
        using namespace st::ssh;
        QObject::connect(&transport, &SshTransport::hostKeyDecisionRequested, &transport, [this](quint64 id, const HostKeyPrompt& p) {
            ++answers.hostKeyPrompts;
            answers.lastHostKeyPrompt = p;
            if (!answers.ignoreAll) transport.answerHostKey(id, answers.hostKey);
        });
        QObject::connect(&transport, &SshTransport::passwordRequested, &transport, [this](quint64 id, const QString&, const QString&, bool) {
            ++answers.passwordPrompts;
            if (answers.ignoreAll) return;
            transport.answerSecret(id, answers.cancelPassword ? std::nullopt
                                                              : std::optional<st::security::SecureString>(st::security::SecureString(answers.password.toStdString())));
        });
        QObject::connect(&transport, &SshTransport::passphraseRequested, &transport, [this](quint64 id, const QString&) {
            ++answers.passphrasePrompts;
            if (answers.ignoreAll) return;
            transport.answerSecret(id, answers.cancelPassphrase ? std::nullopt
                                                                : std::optional<st::security::SecureString>(st::security::SecureString(answers.passphrase.toStdString())));
        });
        QObject::connect(&transport, &SshTransport::keyboardInteractiveRequested, &transport,
                         [this](quint64 id, const QString&, const QString&, const QStringList& prompts, const QList<bool>& echo) {
                             ++answers.kbdPrompts;
                             answers.lastKbdPrompts = prompts;
                             answers.lastKbdEcho = echo;
                             if (answers.ignoreAll) return;
                             std::vector<st::security::SecureString> out;
                             for (int i = 0; i < prompts.size(); ++i) {
                                 out.emplace_back(i < answers.kbdAnswers.size() ? answers.kbdAnswers[i].toStdString() : std::string{});
                             }
                             transport.answerKeyboardInteractive(id, std::move(out));
                         });
        QObject::connect(&transport, &SshTransport::connectionFailed, &transport, [this](int kind, const QString&) {
            failureKind = kind;
            failure = transport.lastError();
        });
        QObject::connect(&transport, &SshTransport::disconnected, &transport, [this](int status) {
            disconnectedSignal = true;
            exitStatus = status;
        });
        QObject::connect(&transport, &SshTransport::notice, &transport, [this](const QString& n) { notices << n; });
        QObject::connect(&transport, &SshTransport::sshStateChanged, &transport, [this](st::ssh::SshState s) { states.push_back(s); });
    }

    static st::ssh::SshSessionConfig prepare(st::ssh::SshSessionConfig c, int cols, int rows) {
        c.columns = static_cast<std::uint16_t>(cols);
        c.rows = static_cast<std::uint16_t>(rows);
        return c;
    }

    st::term::Terminal& term() { return session.terminal(); }
    void type(const QString& text) { session.sendText(text); }
    bool running() const { return transport.state() == st::terminal::TransportState::Open; }
    bool closed() const { return transport.state() == st::terminal::TransportState::Closed; }
    bool failed() const { return transport.state() == st::terminal::TransportState::Failed; }
    bool sawState(st::ssh::SshState s) const { return std::find(states.begin(), states.end(), s) != states.end(); }
};

inline st::ssh::SshSessionConfig localConfig(quint16 port, const QString& user, std::vector<st::ssh::AuthMethod> methods) {
    st::ssh::SshSessionConfig c;
    c.host = "127.0.0.1";
    c.port = port;
    c.username = user.toStdString();
    c.authMethods = std::move(methods);
    c.timeouts.connect = std::chrono::milliseconds(5000);
    return c;
}

}  // namespace sshtest
