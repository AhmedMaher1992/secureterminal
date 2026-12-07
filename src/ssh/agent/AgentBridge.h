#pragma once

#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <variant>

#include "ssh/agent/WindowsAgent.h"
#include "ssh/net/Net.h"

namespace st::ssh::agent {

/// Gives libssh an agent socket on Windows. libssh 0.11 can only talk to an agent through a socket (AF_UNIX path or an
/// already connected descriptor via ssh_set_agent_socket); the Windows OpenSSH agent is a named pipe and Pageant a
/// window message. The bridge creates a connected loopback TCP pair inside this process (the listener exists only until
/// our own connect is accepted, and a foreign connection is rejected), hands one end to libssh and serves the other on
/// its own thread: each request frame is checked (only "list identities" and "sign" pass), sent to the user's agent and
/// the reply copied back. No path, port or pipe is left for any other process to connect to.
class AgentBridge {
public:
    /// Connects to the agent first, so "no agent" is reported before libssh is involved.
    [[nodiscard]] static std::variant<std::unique_ptr<AgentBridge>, std::string> start(const AgentSource& source,
                                                                                       std::chrono::milliseconds requestTimeout);
    ~AgentBridge();
    AgentBridge(const AgentBridge&) = delete;
    AgentBridge& operator=(const AgentBridge&) = delete;

    /// The blocking socket for ssh_set_agent_socket (libssh owns it afterwards and closes it with the session).
    /// It has send/receive timeouts slightly above the request timeout, so a hung agent cannot hang authentication.
    [[nodiscard]] net::SocketHandle releaseLibsshSocket() noexcept;

    [[nodiscard]] std::uint64_t requestsServed() const noexcept { return m_served.load(); }
    [[nodiscard]] std::uint64_t requestsRefused() const noexcept { return m_refused.load(); }
    [[nodiscard]] const char* agentName() const noexcept { return m_agentName; }

private:
    AgentBridge() = default;
    void run(std::stop_token stop);

    AgentSource m_source;
    std::chrono::milliseconds m_timeout{30000};
    std::unique_ptr<AgentConnection> m_agent;
    const char* m_agentName = "";
    net::UniqueSocket m_bridgeEnd;
    net::UniqueSocket m_libsshEnd;
    std::atomic<std::uint64_t> m_served{0};
    std::atomic<std::uint64_t> m_refused{0};
    std::jthread m_thread;
};

}  // namespace st::ssh::agent
