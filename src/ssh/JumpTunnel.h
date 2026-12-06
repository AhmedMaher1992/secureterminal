#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include "ssh/SshConfig.h"
#include "ssh/SshHandshake.h"
#include "ssh/net/Net.h"

namespace st::ssh {

/// A chain of SSH hops (ProxyJump) presented to the final SSH session as one plain byte-stream socket.
///
///   target SshConnection --socket-- [bridge] --direct-tcpip channel-- hop N --...-- hop 1 --TCP-- first jump host
///
/// Every hop is a complete SshConnection that is connected, host-key verified and authenticated through the same
/// `establish()` as any other connection. After a hop is established it is handed to the bridge thread, which is
/// from then on the only thread that touches that hop's libssh session. The establishing thread keeps using only the
/// loopback socket of the *next* connection.
///
/// Ownership: the target SshConnection holds a shared_ptr to the tunnel (SshConnection::adoptTransport) and releases
/// it after freeing its own session. Destroying the tunnel stops and joins the bridge thread, then closes channels,
/// connections and sockets, last hop first. Nothing blocks: every wait is bounded by poll timeouts and stop tokens.
class JumpTunnel {
public:
    ~JumpTunnel();
    JumpTunnel(const JumpTunnel&) = delete;
    JumpTunnel& operator=(const JumpTunnel&) = delete;

    /// Builds the chain for `env.config` (non-empty `jumpChain`), ending in a channel to config.host:config.port.
    /// Runs on the calling (SSH worker) thread; returns an error naming the failing hop ("Jump host 2/3 (host): ...").
    [[nodiscard]] static std::variant<std::shared_ptr<JumpTunnel>, SshError> open(const HandshakeEnv& env, std::stop_token stop);

    /// The socket the target SSH session must use. Valid once, right after open().
    [[nodiscard]] net::UniqueSocket takeSocket() noexcept { return std::move(m_clientSocket); }

    /// Why the bridge stopped, when it stopped on its own (hop connection lost). Empty while healthy.
    [[nodiscard]] std::string failure() const;
    [[nodiscard]] std::size_t hopCount() const noexcept { return m_hopCount; }
    /// Observability for tests: live links and bytes moved through the bridge.
    [[nodiscard]] std::size_t liveLinks() const;
    [[nodiscard]] std::uint64_t bytesBridged() const noexcept { return m_bytes.load(); }

private:
    struct Link;
    JumpTunnel();
    void run(std::stop_token stop);
    void addLink(std::unique_ptr<Link> link);
    void fail(const std::string& why);

    mutable std::mutex m_mutex;
    std::vector<std::unique_ptr<Link>> m_links;  // guarded by m_mutex for insertion; owned/used by the bridge thread
    std::string m_failure;
    net::SocketWaiter m_waiter;  // bridge thread's wait + wake
    net::UniqueSocket m_clientSocket;
    std::size_t m_hopCount = 0;
    std::atomic<std::uint64_t> m_bytes{0};
    std::jthread m_thread;
};

}  // namespace st::ssh
