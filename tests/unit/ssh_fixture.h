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

#include <winsock2.h>
#include <windows.h>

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

// A process (and everything it spawns) that dies when this object or the test process goes away, even if the test
// crashes: otherwise orphaned servers keep ctest's output pipe open and the run hangs until the CTest timeout.
class KillOnCloseJob {
public:
    KillOnCloseJob() = default;
    KillOnCloseJob(const KillOnCloseJob&) = delete;
    KillOnCloseJob& operator=(const KillOnCloseJob&) = delete;
    ~KillOnCloseJob() { reset(); }
    void adopt(qint64 pid) {
        reset();
        m_job = CreateJobObjectW(nullptr, nullptr);
        if (m_job == nullptr) return;
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(m_job, JobObjectExtendedLimitInformation, &info, sizeof info);
        if (HANDLE h = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid))) {
            AssignProcessToJobObject(m_job, h);
            CloseHandle(h);
        }
    }
    void reset() {
        if (m_job != nullptr) {
            CloseHandle(m_job);
            m_job = nullptr;
        }
    }

private:
    HANDLE m_job = nullptr;
};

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
        if (m_process->waitForStarted(10000)) m_job.adopt(m_process->processId());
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
        m_job.reset();
        m_port = 0;
    }
    [[nodiscard]] quint16 port() const { return m_port; }

private:
    std::unique_ptr<QProcess> m_process;
    KillOnCloseJob m_job;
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

// ----------------------------------------------------------------------------------- Docker OpenSSH

// Runs `docker <args>` and returns {exit code, stdout}. -1 = docker missing, could not start or timed out.
struct DockerResult {
    int exitCode = -1;
    QByteArray out;
    QByteArray err;
    [[nodiscard]] bool ok() const { return exitCode == 0; }
};

inline QString dockerPath() {
    static const QString cached = [] {
        const QString env = qEnvironmentVariable("ST_TEST_DOCKER");
        if (!env.isEmpty()) return QFileInfo::exists(env) ? env : QString();
        QString p = QStandardPaths::findExecutable("docker");
        if (p.isEmpty()) p = firstExisting({"C:/Program Files/Docker/Docker/resources/bin/docker.exe"});
        return p;
    }();
    return cached;
}

inline DockerResult docker(const QStringList& args, int timeoutMs = 60000) {
    DockerResult r;
    if (dockerPath().isEmpty()) return r;
    QProcess p;
    p.start(dockerPath(), args);
    if (!p.waitForStarted(10000)) return r;
    if (!p.waitForFinished(timeoutMs)) {
        p.kill();
        p.waitForFinished(5000);
        return r;
    }
    r.exitCode = p.exitStatus() == QProcess::NormalExit ? p.exitCode() : -1;
    r.out = p.readAllStandardOutput();
    r.err = p.readAllStandardError();
    return r;
}

#ifdef ST_SSH_DOCKER_DIR
inline QString dockerContextDir() { return QStringLiteral(ST_SSH_DOCKER_DIR); }
#else
inline QString dockerContextDir() { return {}; }
#endif

/// A throw-away Linux OpenSSH server in a Docker container (tests/ssh/docker): user `tester`, public-key only,
/// TCP forwarding, internal-sftp, bash/vim/less/nano/tmux/htop. The published port is always bound to 127.0.0.1;
/// a container started without publishing is reachable only from other containers on the same Docker network.
/// Removes test containers and networks (label securet-test=1) whose owning test process is gone. A run killed by a
/// timeout or a crash never reaches its destructors, so its container would otherwise stay running; names carry the
/// owner's process id ("securet-sshd-<pid>-<random>", "securet-net-<pid>-<random>"). Called once per process.
inline int reapOrphanedTestContainers() {
    auto ownerAlive = [](const QString& name) {
        const QStringList parts = name.split('-');
        if (parts.size() < 4) return true;  // not ours to judge
        bool ok = false;
        const DWORD pid = parts.at(2).toULong(&ok);
        if (!ok || pid == 0) return true;
        if (pid == static_cast<DWORD>(QCoreApplication::applicationPid())) return true;
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (h == nullptr) return GetLastError() == ERROR_ACCESS_DENIED;  // exists but not ours to open
        DWORD code = 0;
        const bool alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
        CloseHandle(h);
        return alive;
    };
    int removed = 0;
    const DockerResult containers = docker({"ps", "-a", "--filter", "label=securet-test=1", "--format", "{{.Names}}"}, 30000);
    for (const QByteArray& line : containers.out.split('\n')) {
        const QString name = QString::fromUtf8(line).trimmed();
        if (!name.startsWith("securet-sshd-") || ownerAlive(name)) continue;
        if (docker({"rm", "-f", name}, 60000).ok()) {
            ++removed;
            qInfo().noquote() << "removed orphaned test container" << name << "(its test process is gone)";
        }
    }
    const DockerResult networks = docker({"network", "ls", "--filter", "label=securet-test=1", "--format", "{{.Name}}"}, 30000);
    for (const QByteArray& line : networks.out.split('\n')) {
        const QString name = QString::fromUtf8(line).trimmed();
        if (!name.startsWith("securet-net-") || ownerAlive(name)) continue;
        if (docker({"network", "rm", name}, 30000).ok()) ++removed;
    }
    return removed;
}

class DockerSshd {
public:
    DockerSshd() = default;
    DockerSshd(const DockerSshd&) = delete;
    DockerSshd& operator=(const DockerSshd&) = delete;
    ~DockerSshd() { stop(); }

    /// Docker CLI present, daemon answering and the build context compiled in. Cached per process.
    static bool available(QString* why = nullptr) {
        static const QString reason = [] {
            if (dockerContextDir().isEmpty()) return QString("the Docker build context is not compiled into this test");
            if (dockerPath().isEmpty()) return QString("docker CLI not found (set ST_TEST_DOCKER)");
            if (qEnvironmentVariableIsSet("ST_TEST_NO_DOCKER")) return QString("ST_TEST_NO_DOCKER is set");
            DockerResult info = docker({"info", "--format", "{{.OSType}}"}, 30000);
            if (info.exitCode == -1) return QString("docker did not answer");
            // Docker Desktop's Resource Saver pauses the VM when no container runs; while it resumes, API calls fail
            // with "Internal Server Error". Give it up to 3 minutes before deciding the daemon is unusable.
            QElapsedTimer resume;
            resume.start();
            auto usable = [&] { return info.ok() && docker({"ps", "-q"}, 30000).ok(); };
            while (!usable() && resume.elapsed() < 180000) {
                if (!info.err.contains("Internal Server Error") && !info.err.contains("_ping") && info.exitCode != 0 &&
                    resume.elapsed() > 5000) {
                    break;  // not a resume: the daemon is simply not running
                }
                QThread::msleep(3000);
                info = docker({"info", "--format", "{{.OSType}}"}, 30000);
            }
            if (!usable()) return QString("the Docker daemon is not usable: ") + QString::fromUtf8(info.err.left(200)).trimmed();
            if (info.out.trimmed() != "linux") return QString("Docker is not running Linux containers");
            reapOrphanedTestContainers();
            return QString();
        }();
        if (why) *why = reason;
        return reason.isEmpty();
    }

    /// Image tag derived from the build context contents, so edits rebuild and unchanged contexts never rebuild.
    static QString imageTag() {
        QCryptographicHash h(QCryptographicHash::Sha256);
        for (const char* name : {"Dockerfile", "sshd_config", "entrypoint.sh"}) {
            QFile f(QDir(dockerContextDir()).filePath(name));
            if (f.open(QIODevice::ReadOnly)) h.addData(f.readAll());
        }
        return "securet-sshd-test:" + QString::fromLatin1(h.result().toHex().left(16));
    }

    /// Builds the image if it is not present. ST_TEST_DOCKER_OFFLINE=1 points the package manager at a dead proxy,
    /// so the build succeeds only from Docker's layer cache and never downloads packages.
    static bool ensureImage(QString* error) {
        static int state = 0;  // 0 unknown, 1 ready, 2 failed
        static QString lastError;
        if (state == 0) {
            const QString tag = imageTag();
            if (docker({"image", "inspect", "--format", "{{.Id}}", tag}).ok()) {
                state = 1;
            } else {
                QStringList args = {"build", "--quiet", "-t", tag};
                if (qEnvironmentVariable("ST_TEST_DOCKER_OFFLINE") == "1") {
                    for (const char* v : {"http_proxy", "https_proxy", "HTTP_PROXY", "HTTPS_PROXY"}) {
                        args << "--build-arg" << QString("%1=http://127.0.0.1:9").arg(v);
                    }
                }
                args << dockerContextDir();
                const DockerResult b = docker(args, 600000);
                state = b.ok() ? 1 : 2;
                lastError = QString::fromUtf8(b.err.right(800));
            }
        }
        if (error) *error = lastError;
        return state == 1;
    }

    /// Options for containers that are stopped/started or paused during a test (reconnect tests).
    struct Restartable {
        bool keepHostKeys = true;  // the restarted server presents the same host keys
    };
    /// Starts a published container on a fixed free 127.0.0.1 port that survives `docker stop` / `docker start`
    /// (no --rm; stop() still removes it).
    bool startRestartable(const KeyPair& key, Restartable options = {}) {
        m_fixedPort = freeLoopbackPort();
        m_autoRemove = false;
        m_keepHostKeys = options.keepHostKeys;
        const bool ok = start(key, true);
        m_fixedPort = 0;
        m_autoRemove = true;
        m_keepHostKeys = false;
        return ok;
    }
    /// `docker stop` (SIGTERM, then SIGKILL after `graceSeconds`). The container and its port mapping stay.
    bool dockerStop(int graceSeconds = 1) const { return docker({"stop", "-t", QString::number(graceSeconds), m_name}, 60000).ok(); }
    /// `docker start` and wait until sshd listens again (and the published port accepts).
    bool dockerStart() const {
        const int before = listeningCount();
        if (!docker({"start", m_name}, 60000).ok()) return false;
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < 30000) {
            if (listeningCount() > before) return tcpPortAccepts(m_port, 2000);
            QThread::msleep(150);
        }
        return false;
    }
    /// Phase 10: the next start() also runs telnetd on port 23 (published on 127.0.0.1 only) and gives `tester` this
    /// password for /bin/login. Empty: no telnetd.
    void setTelnet(const QString& password) { m_telnetPassword = password; }
    [[nodiscard]] quint16 telnetPort() const { return m_telnetPort; }
    /// Extra NAME=value variables for the next start() (e.g. ST_ALLOW_AGENT_FORWARDING=1).
    void setExtraEnvironment(QStringList env) { m_extraEnv = std::move(env); }
    bool pause() const { return docker({"pause", m_name}).ok(); }
    bool unpause() const { return docker({"unpause", m_name}).ok(); }
    /// Replaces the authorized key inside the running container (the next login with the old key fails).
    bool replaceAuthorizedKey(const KeyPair& key) const {
        return exec(QString("printf '%s\n' '%1 %2 replaced' > /home/tester/.ssh/authorized_keys").arg(key.type, key.base64)).ok();
    }

    /// Starts a container that authorizes `key`. publish: bind port 22 to a free 127.0.0.1 port.
    /// network/alias: also attach to that user-defined Docker network under that name.
    bool start(const KeyPair& key, bool publish = true, const QString& network = {}, const QString& alias = {}) {
        stop();
        QString error;
        if (!ensureImage(&error)) {
            qWarning().noquote() << "docker image build failed:" << error;
            return false;
        }
        m_name = QString("securet-sshd-%1-%2").arg(QCoreApplication::applicationPid()).arg(QRandomGenerator::global()->generate(), 8, 16, QChar('0'));
        QStringList args = {"run", "-d"};
        if (m_autoRemove) args << "--rm";
        args << "--name" << m_name << "--label" << "securet-test=1"
             << "-e" << "ST_AUTHORIZED_KEY=" + key.type + " " + key.base64 + " securet-test";
        if (m_keepHostKeys) args << "-e" << "ST_KEEP_HOST_KEYS=1";
        for (const QString& e : m_extraEnv) args << "-e" << e;
        if (!m_telnetPassword.isEmpty() && publish) {
            args << "-e" << "ST_TELNETD=1" << "-e" << "ST_TELNET_PASSWORD=" + m_telnetPassword << "-p" << "127.0.0.1::23";
        }
        if (publish && m_fixedPort != 0) {
            args << "-p" << QString("127.0.0.1:%1:22").arg(m_fixedPort);  // loopback only, stable across restarts
        } else if (publish) {
            args << "-p" << "127.0.0.1::22";  // loopback only, Docker picks a free port
        } else if (!network.isEmpty()) {
            args << "--network" << network;  // internal network only: unreachable from the host
            if (!alias.isEmpty()) args << "--network-alias" << alias;
        }
        args << imageTag();
        const DockerResult run = docker(args, 120000);
        if (!run.ok()) {
            qWarning().noquote() << "docker run failed:" << QString::fromUtf8(run.err);
            docker({"rm", "-f", m_name}, 60000);  // a timed-out run may still have created it
            m_name.clear();
            return false;
        }
        m_started = true;
        if (publish && !network.isEmpty()) {
            // A published container stays on the default bridge (internal networks cannot publish ports) and is
            // additionally attached to the internal network, which makes it a jump host into that network.
            QStringList connect = {"network", "connect"};
            if (!alias.isEmpty()) connect << "--alias" << alias;
            connect << network << m_name;
            if (!docker(connect).ok()) {
                stop();
                return false;
            }
        }
        if (publish) {
            // e.g. "127.0.0.1:49153". Anything not on loopback is refused outright. Right after a Docker Desktop restart
            // the mapping can be reported empty for a moment, so it is polled briefly.
            DockerResult port;
            QString mapping;
            for (int attempt = 0; attempt < 25 && mapping.isEmpty(); ++attempt) {
                if (attempt > 0) QThread::msleep(200);
                port = docker({"port", m_name, "22/tcp"});
                mapping = QString::fromUtf8(port.out).trimmed().section('\n', 0, 0);
            }
            if (!port.ok() || !mapping.startsWith("127.0.0.1:")) {
                qWarning() << "unexpected port mapping" << mapping;
                stop();
                return false;
            }
            m_port = static_cast<quint16>(mapping.section(':', -1).toUInt());
            if (!m_telnetPassword.isEmpty()) {
                DockerResult tp;
                QString tm;
                for (int attempt = 0; attempt < 25 && tm.isEmpty(); ++attempt) {  // reported late like port 22, see above
                    if (attempt > 0) QThread::msleep(200);
                    tp = docker({"port", m_name, "23/tcp"});
                    tm = QString::fromUtf8(tp.out).trimmed().section('\n', 0, 0);
                }
                if (!tp.ok() || !tm.startsWith("127.0.0.1:")) {
                    qWarning() << "unexpected telnet port mapping" << tm;
                    stop();
                    return false;
                }
                m_telnetPort = static_cast<quint16>(tm.section(':', -1).toUInt());
            }
        }
        // Ready when sshd says it is listening (the Docker port proxy accepts TCP before that).
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < 30000) {
            const DockerResult logs = docker({"logs", m_name}, 10000);
            if ((logs.out + logs.err).contains("Server listening on")) {
                if (m_telnetPort != 0 && !tcpPortAccepts(m_telnetPort, 5000)) continue;
                return !publish || tcpPortAccepts(m_port, 2000);
            }
            QThread::msleep(150);
        }
        qWarning() << "sshd in" << m_name << "did not become ready";
        stop();
        return false;
    }

    /// Attaches the running container to another user-defined network under `alias` (multi-hop topologies).
    bool attach(const QString& network, const QString& alias) const {
        return m_started && docker({"network", "connect", "--alias", alias, network, m_name}).ok();
    }

    void stop() {
        if (m_started && !m_name.isEmpty()) {
            const DockerResult r = docker({"rm", "-f", m_name}, 60000);
            if (!r.ok()) qWarning().noquote() << "could not remove test container" << m_name << QString::fromUtf8(r.err).trimmed();
        }
        m_started = false;
        m_name.clear();
        m_port = 0;
        m_telnetPort = 0;
    }

    /// Runs a command inside the container as `tester` (or root) without going through SSH.
    DockerResult exec(const QString& command, bool asRoot = false) const {
        QStringList args = {"exec"};
        if (!asRoot) args << "-u" << "tester";
        args << m_name << "sh" << "-c" << command;
        return docker(args, 60000);
    }

    /// Starts a command inside the container in the background (`docker exec -d`) and returns at once (Phase 13: probes
    /// that watch the server while a transfer runs).
    bool execDetached(const QString& command, bool asRoot = false) const {
        QStringList args = {"exec", "-d"};
        if (!asRoot) args << "-u" << "tester";
        args << m_name << "sh" << "-c" << command;
        return docker(args, 60000).ok();
    }

    /// The server's own SHA256 host-key fingerprint, computed inside the container by ssh-keygen.
    QString hostKeyFingerprint(const QString& type = "ed25519") const {
        const DockerResult r = exec(QString("ssh-keygen -lf /etc/ssh/ssh_host_%1_key.pub").arg(type), true);
        const QStringList parts = QString::fromUtf8(r.out).trimmed().split(' ');
        return parts.size() >= 2 ? parts[1] : QString();
    }

    [[nodiscard]] quint16 port() const { return m_port; }
    [[nodiscard]] const QString& name() const { return m_name; }
    [[nodiscard]] bool running() const { return m_started; }
    [[nodiscard]] static QString userName() { return QStringLiteral("tester"); }

private:
    int listeningCount() const {
        const DockerResult logs = docker({"logs", m_name}, 10000);
        return static_cast<int>((logs.out + logs.err).count("Server listening on 0.0.0.0"));
    }
    static quint16 freeLoopbackPort() {
        auto l = st::ssh::net::listenTcp("127.0.0.1", 0, 1);
        if (auto* s = std::get_if<st::ssh::net::UniqueSocket>(&l)) return st::ssh::net::localPort(s->get());
        return 0;
    }

    QString m_name;
    quint16 m_port = 0;
    bool m_started = false;
    quint16 m_fixedPort = 0;
    bool m_autoRemove = true;
    bool m_keepHostKeys = false;
    QStringList m_extraEnv;
    QString m_telnetPassword;  // Phase 10: also run telnetd (busybox, /bin/login) with this password for `tester`
    quint16 m_telnetPort = 0;
};

/// A user-defined Docker network for multi-container topologies (ProxyJump chains). Removed on destruction.
class DockerNetwork {
public:
    DockerNetwork() = default;
    DockerNetwork(const DockerNetwork&) = delete;
    DockerNetwork& operator=(const DockerNetwork&) = delete;
    ~DockerNetwork() { remove(); }
    bool create() {
        m_name = QString("securet-net-%1-%2").arg(QCoreApplication::applicationPid()).arg(QRandomGenerator::global()->generate(), 8, 16, QChar('0'));
        // --internal: containers on it cannot reach anything outside the network.
        if (!docker({"network", "create", "--internal", "--label", "securet-test=1", m_name}).ok()) {
            m_name.clear();
            return false;
        }
        return true;
    }
    void remove() {
        if (!m_name.isEmpty()) docker({"network", "rm", m_name});
        m_name.clear();
    }
    [[nodiscard]] const QString& name() const { return m_name; }

private:
    QString m_name;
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

// Like screenContains, but text that the terminal wrapped onto the next row is joined first (a full row continues on
// the next one). For messages whose wrapping depends on the pane's width (Phase 12: the 4-pixel padding took one
// column and wrapped "FOO_NOT_ACCEPTED" inside the word).
inline bool screenContainsWrapped(const st::term::Terminal& t, const std::string& needle) {
    std::string out;
    for (int r = 0; r < t.rows(); ++r) {
        const std::string row = rowText(t, r);
        out += row;
        if (static_cast<int>(row.size()) < t.cols()) out += "\n";
    }
    return out.find(needle) != std::string::npos;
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
