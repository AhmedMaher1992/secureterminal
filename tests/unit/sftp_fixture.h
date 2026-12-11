#pragma once

// Shared helpers for the SFTP tests: a scripted SshInteraction, deterministic test files, checksums and a thread-safe
// recorder around SftpService (its callbacks run on the worker thread).

#include <windows.h>
#include <psapi.h>

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>
#include <condition_variable>
#include <map>
#include <mutex>
#include <set>

#include "security/HostKeyStore.h"
#include "sftp/SftpService.h"
#include "ssh_fixture.h"

namespace sftptest {

using namespace st::sftp;

// Answers every prompt immediately from fixed values. The password is only ever held in memory.
class ScriptedInteraction : public st::ssh::SshInteraction {
public:
    st::ssh::HostKeyDecision hostKey = st::ssh::HostKeyDecision::Reject;
    std::string passwordValue;
    std::atomic<int> hostKeyPrompts{0};
    std::atomic<int> passwordPrompts{0};

    st::ssh::HostKeyDecision confirmHostKey(const st::ssh::HostKeyPrompt&, std::stop_token) override {
        ++hostKeyPrompts;
        return hostKey;
    }
    std::optional<st::security::SecureString> password(const std::string&, const std::string&, st::ssh::PasswordReason,
                                                       std::stop_token) override {
        ++passwordPrompts;
        return st::security::SecureString(passwordValue);
    }
    std::optional<st::security::SecureString> passphrase(const std::string&, std::stop_token) override { return std::nullopt; }
    std::optional<std::vector<st::security::SecureString>> keyboardInteractive(const st::ssh::KeyboardInteractiveRequest&,
                                                                               std::stop_token) override {
        return std::nullopt;
    }
};

struct Listing {
    SftpPath path;
    std::vector<SftpFileInfo> entries;
    int chunks = 0;
    SftpError error;
    bool done = false;
};

/// Runs an SftpService and records everything its callbacks report. All waiting is plain polling with timeouts so
/// a hung service fails the test instead of hanging it.
class Rig {
public:
    Rig(st::ssh::SshSessionConfig config, std::shared_ptr<st::security::HostKeyStore> store, std::shared_ptr<ScriptedInteraction> interaction,
        SftpServiceOptions options = {})
        : interaction(std::move(interaction)) {
        SftpCallbacks cb;
        cb.onState = [this](SftpState s) {
            std::lock_guard lock(m);
            states.push_back(s);
            cv.notify_all();
        };
        cb.onSshState = [this](st::ssh::SshState s) {
            std::lock_guard lock(m);
            sshStates.push_back(s);
        };
        cb.onNotice = [this](const std::string& t) {
            std::lock_guard lock(m);
            notices.push_back(t);
        };
        cb.onDirectory = [this](RequestId id, const SftpPath& path, std::vector<SftpFileInfo>&& entries, bool last, const SftpError& e) {
            std::lock_guard lock(m);
            Listing& l = listings[id];
            l.path = path;
            for (auto& x : entries) l.entries.push_back(std::move(x));
            ++l.chunks;
            if (last) {
                l.done = true;
                l.error = e;
            }
            cv.notify_all();
        };
        cb.onResult = [this](RequestId id, const SftpOperationResult& r) {
            std::lock_guard lock(m);
            results[id] = r;
            cv.notify_all();
        };
        cb.onTransfer = [this](const TransferProgress& p) {
            std::lock_guard lock(m);
            history[p.id].push_back(p);
            if (p.state == TransferState::Queued || isFinal(p.state)) {
                activeSet.erase(p.id);
            } else {
                activeSet.insert(p.id);
                peakActive = std::max(peakActive, activeSet.size());
            }
            cv.notify_all();
        };
        cb.onFinished = [this](const SftpError& e) {
            std::lock_guard lock(m);
            finished = e;
            isFinished = true;
            cv.notify_all();
        };
        service = std::make_unique<SftpService>(std::move(config), std::move(store), this->interaction, std::move(cb), options);
        service->start();
    }
    ~Rig() {
        if (service) {
            service->requestDisconnect();
            service->waitForFinished(std::chrono::seconds(10));
        }
    }

    template <class Pred>
    bool waitFor(Pred pred, int ms = 30000) {
        std::unique_lock lock(m);
        return cv.wait_for(lock, std::chrono::milliseconds(ms), pred);
    }
    bool waitState(SftpState s, int ms = 30000) {
        return waitFor([&] { return !states.empty() && std::find(states.begin(), states.end(), s) != states.end(); }, ms);
    }
    // True once the session reached Ready. (Phase 12: it used to return "state is not Failed" after the wait, which was
    // true for a failed login that had already moved on from Failed to Closed.)
    bool ready(int ms = 30000) {
        waitFor([&] { return std::find(states.begin(), states.end(), SftpState::Ready) != states.end() || std::find(states.begin(), states.end(), SftpState::Failed) != states.end(); }, ms);
        return sawState(SftpState::Ready);
    }
    bool sawState(SftpState s) {
        std::lock_guard lock(m);
        return std::find(states.begin(), states.end(), s) != states.end();
    }

    std::optional<Listing> list(const SftpPath& path, int ms = 30000) {
        auto id = service->listDirectory(path);
        if (std::holds_alternative<SftpError>(id)) {
            return std::nullopt;
        }
        const RequestId rid = std::get<RequestId>(id);
        if (!waitFor([&] { return listings.count(rid) && listings[rid].done; }, ms)) {
            return std::nullopt;
        }
        std::lock_guard lock(m);
        return listings[rid];
    }

    std::optional<SftpOperationResult> result(const std::variant<RequestId, SftpError>& id, int ms = 30000) {
        if (std::holds_alternative<SftpError>(id)) {
            SftpOperationResult r;
            r.error = std::get<SftpError>(id);
            return r;
        }
        const RequestId rid = std::get<RequestId>(id);
        if (!waitFor([&] { return results.count(rid) > 0; }, ms)) {
            return std::nullopt;
        }
        std::lock_guard lock(m);
        return results[rid];
    }

    TransferProgress waitTransfer(TransferId id, int ms = 120000) {
        waitFor([&] { return !history[id].empty() && isFinal(history[id].back().state); }, ms);
        std::lock_guard lock(m);
        return history[id].empty() ? TransferProgress{} : history[id].back();
    }
    TransferId transfer(const TransferRequest& r) {
        auto id = service->startTransfer(r);
        return std::holds_alternative<TransferId>(id) ? std::get<TransferId>(id) : 0;
    }

    std::shared_ptr<ScriptedInteraction> interaction;
    std::unique_ptr<SftpService> service;
    std::mutex m;
    std::condition_variable cv;
    std::vector<SftpState> states;
    std::vector<st::ssh::SshState> sshStates;
    std::vector<std::string> notices;
    std::map<RequestId, Listing> listings;
    std::map<RequestId, SftpOperationResult> results;
    std::map<TransferId, std::vector<TransferProgress>> history;
    std::set<TransferId> activeSet;
    std::size_t peakActive = 0;
    SftpError finished;
    bool isFinished = false;
};

// ---------------------------------------------------------------------------------------- test data

inline QByteArray pseudoRandom(qint64 size, quint64 seed = 0x9E3779B97F4A7C15ull) {
    QByteArray data(static_cast<qsizetype>(size), Qt::Uninitialized);
    quint64 x = seed;
    char* p = data.data();
    for (qint64 i = 0; i < size; ++i) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        p[i] = static_cast<char>(x >> 24);
    }
    return data;
}

inline bool writeFile(const QString& path, const QByteArray& data) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(data) == data.size();
}

// Streams a file through SHA-256 (never holds it in memory).
inline QByteArray sha256(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        return {};
    }
    QCryptographicHash h(QCryptographicHash::Sha256);
    h.addData(&f);
    return h.result().toHex();
}

// Writes a large deterministic file in blocks (bounded memory) and returns its SHA-256.
inline QByteArray writeLargeFile(const QString& path, qint64 size) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) {
        return {};
    }
    QCryptographicHash h(QCryptographicHash::Sha256);
    const QByteArray block = pseudoRandom(1 << 20);
    for (qint64 left = size; left > 0;) {
        const qint64 n = std::min<qint64>(left, block.size());
        f.write(block.constData(), n);
        h.addData(QByteArrayView(block.constData(), n));
        left -= n;
    }
    return h.result().toHex();
}

inline double workingSetMiB() {
    PROCESS_MEMORY_COUNTERS c{};
    GetProcessMemoryInfo(GetCurrentProcess(), &c, sizeof c);
    return static_cast<double>(c.WorkingSetSize) / (1024.0 * 1024.0);
}

inline st::ssh::SshSessionConfig passwordConfig(quint16 port, const char* user = "tester") {
    auto c = sshtest::localConfig(port, QString::fromLatin1(user), {{st::ssh::AuthMethodKind::Password, {}}});
    c.hostKeyPolicy = st::ssh::HostKeyPolicy::AcceptNew;
    c.keepalive.interval = std::chrono::seconds(5);
    return c;
}

}  // namespace sftptest
