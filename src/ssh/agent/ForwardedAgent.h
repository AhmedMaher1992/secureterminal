#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "ssh/agent/WindowsAgent.h"

namespace st::ssh::agent {

/// Serves the agent requests that arrive on forwarded "auth-agent@openssh.com" channels. The SSH worker reads frames
/// from those channels and submits the allowed ones (list identities, sign; see isAllowedRequest); this object answers
/// them on its own thread, one agent connection per channel, so a slow agent (a confirmation prompt, a smart card)
/// never stalls terminal I/O. Replies are picked up by the worker, which is woken through `wake`.
class ForwardedAgent {
public:
    ForwardedAgent(AgentSource source, std::chrono::milliseconds requestTimeout, std::function<void()> wake);
    ~ForwardedAgent();
    ForwardedAgent(const ForwardedAgent&) = delete;
    ForwardedAgent& operator=(const ForwardedAgent&) = delete;

    /// `request` is one message body (type byte first) of stream `stream`.
    void submit(int stream, std::string request);
    /// Reply frames (length prefix included) produced since the last call, in request order per stream.
    [[nodiscard]] std::vector<std::pair<int, std::string>> takeReplies();
    /// The channel of `stream` closed: its agent connection is dropped.
    void close(int stream);

    [[nodiscard]] std::uint64_t served() const noexcept { return m_served.load(); }
    [[nodiscard]] std::uint64_t failed() const noexcept { return m_failed.load(); }

private:
    void run(std::stop_token stop);

    AgentSource m_source;
    std::chrono::milliseconds m_timeout;
    std::function<void()> m_wake;
    std::mutex m_mutex;
    std::condition_variable_any m_cv;
    std::deque<std::pair<int, std::string>> m_requests;
    std::vector<std::pair<int, std::string>> m_replies;
    std::vector<int> m_closed;
    std::map<int, std::unique_ptr<AgentConnection>> m_connections;  // worker thread of this object only
    std::atomic<std::uint64_t> m_served{0};
    std::atomic<std::uint64_t> m_failed{0};
    std::jthread m_thread;
};

}  // namespace st::ssh::agent
