#pragma once
// Phase 10 test helpers: a scripted TCP peer on loopback (IPv4 or IPv6) built on the st::ssh::net socket layer, and a
// collector for a transport's received bytes.
#include <QByteArray>
#include <QObject>
#include <QSignalSpy>
#include <QtTest>

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

#include "ssh/net/Net.h"
#include "terminal/TerminalTransport.h"

namespace conntest {

namespace net = st::ssh::net;

/// One accepted connection, driven by `script` on its own thread with a blocking socket.
class TcpPeer {
public:
    using Script = std::function<void(net::SocketHandle client, TcpPeer& peer)>;

    explicit TcpPeer(Script script, const char* bindAddress = "127.0.0.1") : m_script(std::move(script)) {
        auto listener = net::listenTcp(bindAddress, 0, 4);
        if (auto* s = std::get_if<net::UniqueSocket>(&listener)) {
            m_listener = std::move(*s);
            m_port = net::localPort(m_listener.get());
        }
        m_thread = std::thread([this] { run(); });
    }
    ~TcpPeer() {
        m_stop = true;
        if (m_thread.joinable()) m_thread.join();
    }
    [[nodiscard]] std::uint16_t port() const { return m_port; }
    [[nodiscard]] bool listening() const { return m_listener.valid(); }
    [[nodiscard]] QByteArray received() {
        std::lock_guard lock(m_mutex);
        return m_received;
    }
    [[nodiscard]] bool stopping() const { return m_stop.load(); }
    [[nodiscard]] bool done() const { return m_done.load(); }

    // Helpers for scripts (blocking socket).
    bool sendAll(net::SocketHandle s, const QByteArray& data) {
        qsizetype off = 0;
        while (off < data.size() && !m_stop) {
            net::IoStatus io = net::IoStatus::Ok;
            const long n = net::sendSome(s, data.constData() + off, static_cast<std::size_t>(data.size() - off), io);
            if (io == net::IoStatus::Error || io == net::IoStatus::Closed) return false;
            if (n > 0) off += n;
            else std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return off == data.size();
    }
    /// Reads until `predicate(received so far)` holds, the peer closes, or `ms` passes.
    bool readUntil(net::SocketHandle s, const std::function<bool(const QByteArray&)>& predicate, int ms = 10000) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        char buffer[4096];
        while (std::chrono::steady_clock::now() < deadline && !m_stop) {
            {
                std::lock_guard lock(m_mutex);
                if (predicate(m_received)) return true;
            }
            net::IoStatus io = net::IoStatus::Ok;
            const long n = net::recvSome(s, buffer, sizeof buffer, io);
            if (io == net::IoStatus::Closed || io == net::IoStatus::Error) return false;
            if (n > 0) {
                std::lock_guard lock(m_mutex);
                m_received.append(buffer, n);
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        std::lock_guard lock(m_mutex);
        return predicate(m_received);
    }

private:
    void run() {
        net::UniqueSocket client;
        while (!m_stop && m_listener.valid()) {
            client = net::acceptTcp(m_listener.get());
            if (client.valid()) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        if (client.valid()) m_script(client.get(), *this);
        m_done = true;
    }
    Script m_script;
    net::UniqueSocket m_listener;
    std::uint16_t m_port = 0;
    std::thread m_thread;
    std::atomic<bool> m_stop{false};
    std::atomic<bool> m_done{false};
    std::mutex m_mutex;
    QByteArray m_received;
};

/// Accepts connections one after another on the same port; `script(index, socket)` runs for each.
class MultiPeer {
public:
    using Script = std::function<void(int index, net::SocketHandle client, MultiPeer& peer)>;
    explicit MultiPeer(Script script, const char* bindAddress = "127.0.0.1") : m_script(std::move(script)) {
        auto listener = net::listenTcp(bindAddress, 0, 8);
        if (auto* s = std::get_if<net::UniqueSocket>(&listener)) {
            m_listener = std::move(*s);
            m_port = net::localPort(m_listener.get());
        }
        m_thread = std::thread([this] {
            for (int index = 0; !m_stop && m_listener.valid();) {
                net::UniqueSocket client = net::acceptTcp(m_listener.get());
                if (!client.valid()) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    continue;
                }
                m_accepted = index + 1;
                m_script(index++, client.get(), *this);
            }
        });
    }
    ~MultiPeer() {
        m_stop = true;
        if (m_thread.joinable()) m_thread.join();
    }
    [[nodiscard]] std::uint16_t port() const { return m_port; }
    [[nodiscard]] int accepted() const { return m_accepted.load(); }
    [[nodiscard]] bool stopping() const { return m_stop.load(); }
    static bool sendAll(net::SocketHandle s, const QByteArray& data) {
        qsizetype off = 0;
        while (off < data.size()) {
            net::IoStatus io = net::IoStatus::Ok;
            const long n = net::sendSome(s, data.constData() + off, static_cast<std::size_t>(data.size() - off), io);
            if (io == net::IoStatus::Error || io == net::IoStatus::Closed) return false;
            if (n > 0) off += n;
            else std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return true;
    }
    /// Echoes until the client goes or the peer stops.
    void echo(net::SocketHandle s) {
        char buffer[4096];
        while (!m_stop) {
            net::IoStatus io = net::IoStatus::Ok;
            const long n = net::recvSome(s, buffer, sizeof buffer, io);
            if (io == net::IoStatus::Closed || io == net::IoStatus::Error) return;
            if (n > 0) sendAll(s, QByteArray(buffer, n));
            else std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }

private:
    Script m_script;
    net::UniqueSocket m_listener;
    std::uint16_t m_port = 0;
    std::thread m_thread;
    std::atomic<bool> m_stop{false};
    std::atomic<int> m_accepted{0};
};

/// Like MultiPeer, but every connection has its own thread, so several can be open at the same time (Phase 15: clones).
class ParallelPeer {
public:
    using Script = std::function<void(int index, net::SocketHandle client, ParallelPeer& peer)>;
    explicit ParallelPeer(Script script) : m_script(std::move(script)) {
        auto listener = net::listenTcp("127.0.0.1", 0, 16);
        if (auto* s = std::get_if<net::UniqueSocket>(&listener)) {
            m_listener = std::move(*s);
            m_port = net::localPort(m_listener.get());
        }
        m_accept = std::thread([this] {
            for (int index = 0; !m_stop && m_listener.valid();) {
                net::UniqueSocket client = net::acceptTcp(m_listener.get());
                if (!client.valid()) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    continue;
                }
                m_clients.emplace_back([this, n = index++, socket = std::move(client)] { m_script(n, socket.get(), *this); });
            }
        });
    }
    ~ParallelPeer() {
        m_stop = true;
        if (m_accept.joinable()) m_accept.join();
        for (auto& t : m_clients) t.join();
    }
    [[nodiscard]] std::uint16_t port() const { return m_port; }
    /// Echoes until the client goes or the peer stops.
    void echo(net::SocketHandle s) {
        char buffer[4096];
        while (!m_stop) {
            net::IoStatus io = net::IoStatus::Ok;
            const long n = net::recvSome(s, buffer, sizeof buffer, io);
            if (io == net::IoStatus::Closed || io == net::IoStatus::Error) return;
            if (n > 0) MultiPeer::sendAll(s, QByteArray(buffer, n));
            else std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }

private:
    Script m_script;
    net::UniqueSocket m_listener;
    std::uint16_t m_port = 0;
    std::atomic<bool> m_stop{false};
    std::vector<std::thread> m_clients;  // only the accepting thread adds
    std::thread m_accept;
};

/// Collects everything a transport emits as received data.
struct Collector {
    QByteArray data;
    QMetaObject::Connection connection;
    explicit Collector(st::terminal::TerminalTransport& t) {
        connection = QObject::connect(&t, &st::terminal::TerminalTransport::dataReceived, [this](const QByteArray& d) { data += d; });
    }
    ~Collector() { QObject::disconnect(connection); }
};

/// A port nobody listens on (bound once, then released).
inline std::uint16_t closedPort() {
    auto listener = net::listenTcp("127.0.0.1", 0, 1);
    auto* s = std::get_if<net::UniqueSocket>(&listener);
    return s ? net::localPort(s->get()) : 1;
}

}  // namespace conntest
