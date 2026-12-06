#pragma once

// Shared helpers for the forwarding / jump-host tests: a TCP echo server and TCP client built on the product's own
// non-blocking socket layer, a recorder around ForwardingService, and process-resource probes (threads, handles).

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <tlhelp32.h>

#include <atomic>
#include <chrono>
#include <thread>

#include "forwarding/ForwardingService.h"
#include "sftp_fixture.h"
#include "ssh/net/Net.h"

namespace fwdtest {

namespace net = st::ssh::net;
using namespace st::forwarding;

inline qint64 nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

inline DWORD processThreadCount() {
    DWORD count = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return 0;
    }
    THREADENTRY32 e{};
    e.dwSize = sizeof e;
    const DWORD me = GetCurrentProcessId();
    for (BOOL ok = Thread32First(snap, &e); ok; ok = Thread32Next(snap, &e)) {
        if (e.th32OwnerProcessID == me) {
            ++count;
        }
    }
    CloseHandle(snap);
    return count;
}

inline DWORD processHandleCount() {
    DWORD n = 0;
    GetProcessHandleCount(GetCurrentProcess(), &n);
    return n;
}

/// A connected TCP socket with blocking-style helpers that always have a deadline.
class Conn {
public:
    Conn() = default;
    explicit Conn(net::UniqueSocket s) : m_socket(std::move(s)) {}
    bool open(const std::string& host, quint16 port, int timeoutMs = 5000) {
        net::ConnectOptions o;
        o.host = host;
        o.port = port;
        o.timeout = std::chrono::milliseconds(timeoutMs);
        std::stop_source never;
        auto r = net::connectTcp(o, never.get_token());
        if (!std::holds_alternative<net::UniqueSocket>(r)) {
            m_error = std::get<st::ssh::SshError>(r).message;
            return false;
        }
        m_socket = std::move(std::get<net::UniqueSocket>(r));
        return true;
    }
    [[nodiscard]] bool valid() const { return m_socket.valid(); }
    [[nodiscard]] const std::string& error() const { return m_error; }
    net::SocketHandle handle() const { return m_socket.get(); }
    void close() { m_socket.reset(); }

    bool sendAll(const char* data, std::size_t size, int timeoutMs = 20000) {
        const qint64 end = nowMs() + timeoutMs;
        std::size_t sent = 0;
        while (sent < size) {
            net::IoStatus st;
            const long n = net::sendSome(m_socket.get(), data + sent, size - sent, st);
            if (n > 0) {
                sent += static_cast<std::size_t>(n);
                continue;
            }
            if (st != net::IoStatus::WouldBlock && st != net::IoStatus::Ok) {
                return false;
            }
            if (nowMs() > end) {
                return false;
            }
            Sleep(1);
        }
        return true;
    }
    bool sendAll(const QByteArray& d, int timeoutMs = 20000) { return sendAll(d.constData(), static_cast<std::size_t>(d.size()), timeoutMs); }

    /// Reads up to `size` bytes; returns what arrived. `closed` is set when the peer closed (EOF/reset).
    QByteArray recvExactly(std::size_t size, int timeoutMs = 20000, bool* closed = nullptr) {
        QByteArray out;
        out.reserve(static_cast<qsizetype>(size));
        char buf[65536];
        const qint64 end = nowMs() + timeoutMs;
        while (static_cast<std::size_t>(out.size()) < size) {
            net::IoStatus st;
            const long n = net::recvSome(m_socket.get(), buf, std::min<std::size_t>(sizeof buf, size - static_cast<std::size_t>(out.size())), st);
            if (n > 0) {
                out.append(buf, n);
                continue;
            }
            if (st == net::IoStatus::Closed || st == net::IoStatus::Error) {
                if (closed) *closed = true;
                break;
            }
            if (nowMs() > end) {
                break;
            }
            Sleep(1);
        }
        return out;
    }
    /// True once the peer closed the connection (any pending data is discarded).
    bool waitClosed(int timeoutMs = 10000) {
        char buf[4096];
        const qint64 end = nowMs() + timeoutMs;
        while (nowMs() < end) {
            net::IoStatus st;
            const long n = net::recvSome(m_socket.get(), buf, sizeof buf, st);
            if (n == 0 && (st == net::IoStatus::Closed || st == net::IoStatus::Error)) {
                return true;
            }
            if (n == 0) {
                Sleep(2);
            }
        }
        return false;
    }
    void shutdownWrite() { net::shutdownSend(m_socket.get()); }

private:
    net::UniqueSocket m_socket;
    std::string m_error;
};

/// TCP echo server on one thread; per-connection buffering is bounded (64 KiB).
class EchoServer {
public:
    ~EchoServer() { stop(); }
    bool start(const std::string& bindAddress = "127.0.0.1", quint16 port = 0) {
        auto l = net::listenTcp(bindAddress, port, 64);
        if (!std::holds_alternative<net::UniqueSocket>(l)) {
            return false;
        }
        m_listener = std::move(std::get<net::UniqueSocket>(l));
        m_port = net::localPort(m_listener.get());
        m_thread = std::thread([this] { run(); });
        return true;
    }
    void stop() {
        m_stop = true;
        if (m_thread.joinable()) {
            m_thread.join();
        }
        m_listener.reset();
    }
    [[nodiscard]] quint16 port() const { return m_port; }
    [[nodiscard]] int accepted() const { return m_accepted.load(); }
    [[nodiscard]] std::uint64_t bytesEchoed() const { return m_echoed.load(); }

private:
    struct Peer {
        net::UniqueSocket socket;
        char buf[65536];
        std::size_t begin = 0, end = 0;
        bool eof = false;
        bool shutdownDone = false;
    };
    void run() {
        std::vector<std::unique_ptr<Peer>> peers;
        while (!m_stop) {
            bool progress = false;
            for (;;) {
                auto c = net::acceptTcp(m_listener.get());
                if (!c.valid()) break;
                auto p = std::make_unique<Peer>();
                p->socket = std::move(c);
                peers.push_back(std::move(p));
                ++m_accepted;
                progress = true;
            }
            for (auto& p : peers) {
                net::IoStatus st;
                if (p->begin < p->end) {
                    const long n = net::sendSome(p->socket.get(), p->buf + p->begin, p->end - p->begin, st);
                    if (n > 0) {
                        p->begin += static_cast<std::size_t>(n);
                        m_echoed += static_cast<std::uint64_t>(n);
                        progress = true;
                    } else if (st == net::IoStatus::Closed || st == net::IoStatus::Error) {
                        p->eof = true;
                        p->begin = p->end = 0;
                    }
                }
                if (p->begin == p->end && !p->eof) {
                    p->begin = p->end = 0;
                    const long n = net::recvSome(p->socket.get(), p->buf, sizeof p->buf, st);
                    if (n > 0) {
                        p->end = static_cast<std::size_t>(n);
                        progress = true;
                    } else if (st == net::IoStatus::Closed || st == net::IoStatus::Error) {
                        p->eof = true;
                        progress = true;
                    }
                }
                if (p->eof && p->begin == p->end && !p->shutdownDone) {
                    net::shutdownSend(p->socket.get());
                    p->shutdownDone = true;
                }
            }
            peers.erase(std::remove_if(peers.begin(), peers.end(), [](const auto& p) { return p->shutdownDone && p->eof; }), peers.end());
            if (!progress) {
                Sleep(1);
            }
        }
    }
    net::UniqueSocket m_listener;
    quint16 m_port = 0;
    std::thread m_thread;
    std::atomic<bool> m_stop{false};
    std::atomic<int> m_accepted{0};
    std::atomic<std::uint64_t> m_echoed{0};
};

/// Pushes `size` deterministic bytes through `conn` (writer thread) and verifies that exactly the same bytes come back.
/// Returns SHA-256 mismatch information through the result.
struct EchoResult {
    bool ok = false;
    qint64 received = 0;
    double seconds = 0;
    double workingSetGrowthMiB = 0;
    QByteArray sentHash, receivedHash;
};

inline EchoResult echoRoundTrip(Conn& conn, qint64 size, int timeoutMs = 180000) {
    EchoResult r;
    const double baseline = sftptest::workingSetMiB();
    double peak = baseline;
    QCryptographicHash sent(QCryptographicHash::Sha256), got(QCryptographicHash::Sha256);
    const QByteArray block = sftptest::pseudoRandom(1 << 20);
    std::atomic<bool> writerOk{true};
    const qint64 start = nowMs();
    std::thread writer([&] {
        for (qint64 left = size; left > 0;) {
            const qint64 n = std::min<qint64>(left, block.size());
            sent.addData(QByteArrayView(block.constData(), n));
            if (!conn.sendAll(block.constData(), static_cast<std::size_t>(n), timeoutMs)) {
                writerOk = false;
                return;
            }
            left -= n;
        }
    });
    char buf[65536];
    const qint64 end = start + timeoutMs;
    int sampleCounter = 0;
    while (r.received < size && nowMs() < end) {
        net::IoStatus st;
        const long n = net::recvSome(conn.handle(), buf, sizeof buf, st);
        if (n > 0) {
            got.addData(QByteArrayView(buf, n));
            r.received += n;
            if ((++sampleCounter & 63) == 0) {
                peak = std::max(peak, sftptest::workingSetMiB());
            }
        } else if (st == net::IoStatus::Closed || st == net::IoStatus::Error) {
            break;
        } else {
            Sleep(1);
        }
    }
    writer.join();
    r.seconds = static_cast<double>(nowMs() - start) / 1000.0;
    r.workingSetGrowthMiB = peak - baseline;
    r.sentHash = sent.result().toHex();
    r.receivedHash = got.result().toHex();
    r.ok = writerOk && r.received == size && r.sentHash == r.receivedHash;
    return r;
}

/// A ForwardingService plus a thread-safe record of what it reported.
class FwdRig {
public:
    FwdRig(st::ssh::SshSessionConfig config, std::shared_ptr<st::security::HostKeyStore> store,
           std::shared_ptr<st::ssh::SshInteraction> interaction, ForwardLimits limits = {}) {
        ForwardingCallbacks cb;
        cb.onState = [this](ServiceState s) {
            std::lock_guard lock(m);
            states.push_back(s);
        };
        cb.onNotice = [this](const std::string& t) {
            std::lock_guard lock(m);
            notices.push_back(t);
        };
        cb.onRuleStatus = [this](const std::string& id, const ForwardStatus& st) {
            std::lock_guard lock(m);
            history[id].push_back(st.state);
        };
        cb.onFinished = [this](const st::ssh::SshError& e) {
            std::lock_guard lock(m);
            finishedError = e;
            isFinished = true;
        };
        service = std::make_unique<ForwardingService>(std::move(config), std::move(store), std::move(interaction), std::move(cb), limits);
        service->start();
    }
    ~FwdRig() {
        service->requestDisconnect();
        service.reset();
    }

    template <class F>
    bool waitFor(F&& predicate, int timeoutMs = 30000) {
        const qint64 end = nowMs() + timeoutMs;
        while (nowMs() < end) {
            if (predicate()) return true;
            Sleep(5);
        }
        return predicate();
    }
    bool waitReady(int timeoutMs = 30000) {
        return waitFor([&] { return service->state() == ServiceState::Ready || service->finished(); }, timeoutMs) &&
               service->state() == ServiceState::Ready;
    }
    bool waitRule(const std::string& id, ForwardState s, int timeoutMs = 15000) {
        return waitFor(
            [&] {
                const auto st = service->status(id);
                return st && st->state == s;
            },
            timeoutMs);
    }
    bool finished() {
        std::lock_guard lock(m);
        return isFinished;
    }
    st::ssh::SshError error() {
        std::lock_guard lock(m);
        return finishedError;
    }
    bool sawNotice(const std::string& part) {
        std::lock_guard lock(m);
        return std::any_of(notices.begin(), notices.end(), [&](const std::string& n) { return n.find(part) != std::string::npos; });
    }

    /// Adds and starts a rule, waits until it is Active (or the given final state); returns its id.
    std::string add(ForwardRule rule, ForwardState expect = ForwardState::Active) {
        const auto problem = service->addRule(rule);
        if (problem) {
            qWarning() << "addRule:" << QString::fromStdString(*problem);
            return {};
        }
        const auto all = service->rules();
        std::string id;
        for (const auto& r : all) {
            if (r.name == rule.name && !rule.name.empty()) id = r.id;
        }
        if (id.empty() && !all.empty()) id = all.back().id;
        (void)service->startRule(id);
        return waitRule(id, expect) ? id : std::string();
    }

    std::unique_ptr<ForwardingService> service;
    std::mutex m;
    std::vector<ServiceState> states;
    std::vector<std::string> notices;
    std::map<std::string, std::vector<ForwardState>> history;
    st::ssh::SshError finishedError;
    bool isFinished = false;
};

inline ForwardRule localRule(const std::string& name, quint16 destPort, const std::string& destHost = "127.0.0.1", quint16 bindPort = 0) {
    ForwardRule r;
    r.name = name;
    r.kind = ForwardKind::Local;
    r.bindAddress = "127.0.0.1";
    r.bindPort = bindPort;
    r.destHost = destHost;
    r.destPort = destPort;
    return r;
}

inline ForwardRule dynamicRule(const std::string& name, quint16 bindPort = 0) {
    ForwardRule r;
    r.name = name;
    r.kind = ForwardKind::Dynamic;
    r.bindAddress = "127.0.0.1";
    r.bindPort = bindPort;
    return r;
}

inline ForwardRule remoteRule(const std::string& name, quint16 localDestPort, quint16 remotePort = 0) {
    ForwardRule r;
    r.name = name;
    r.kind = ForwardKind::Remote;
    r.bindAddress = "127.0.0.1";
    r.bindPort = remotePort;
    r.destHost = "127.0.0.1";
    r.destPort = localDestPort;
    return r;
}

/// SOCKS5 CONNECT through `proxyPort`. Returns the reply code (0 = succeeded) or -1 when the proxy closed first.
inline int socksConnect(Conn& c, quint16 proxyPort, const QByteArray& address, quint8 addressType, quint16 port) {
    if (!c.open("127.0.0.1", proxyPort)) return -1;
    if (!c.sendAll(QByteArray("\x05\x01\x00", 3))) return -1;
    const QByteArray greeting = c.recvExactly(2, 10000);
    if (greeting.size() != 2 || greeting[0] != 5 || greeting[1] != 0) return -1;
    QByteArray request("\x05\x01\x00", 3);
    request.append(static_cast<char>(addressType));
    if (addressType == 3) request.append(static_cast<char>(address.size()));
    request.append(address);
    request.append(static_cast<char>(port >> 8));
    request.append(static_cast<char>(port & 0xff));
    if (!c.sendAll(request)) return -1;
    const QByteArray reply = c.recvExactly(10, 20000);
    if (reply.size() < 10) return -1;
    return static_cast<quint8>(reply[1]);
}

inline QByteArray ipv4Bytes(quint8 a, quint8 b, quint8 c, quint8 d) {
    QByteArray out;
    out.append(static_cast<char>(a));
    out.append(static_cast<char>(b));
    out.append(static_cast<char>(c));
    out.append(static_cast<char>(d));
    return out;
}

}  // namespace fwdtest
