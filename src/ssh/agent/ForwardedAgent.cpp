#include "ssh/agent/ForwardedAgent.h"

#include "common/Logger.h"
#include "ssh/agent/AgentProtocol.h"

namespace st::ssh::agent {

ForwardedAgent::ForwardedAgent(AgentSource source, std::chrono::milliseconds requestTimeout, std::function<void()> wake)
    : m_source(std::move(source)), m_timeout(requestTimeout), m_wake(std::move(wake)) {
    m_thread = std::jthread([this](std::stop_token stop) { run(stop); });
}

ForwardedAgent::~ForwardedAgent() {
    m_thread.request_stop();
    m_cv.notify_all();
    if (m_thread.joinable()) {
        m_thread.join();
    }
}

void ForwardedAgent::submit(int stream, std::string request) {
    {
        std::lock_guard lock(m_mutex);
        m_requests.emplace_back(stream, std::move(request));
    }
    m_cv.notify_all();
}

std::vector<std::pair<int, std::string>> ForwardedAgent::takeReplies() {
    std::lock_guard lock(m_mutex);
    return std::exchange(m_replies, {});
}

void ForwardedAgent::close(int stream) {
    {
        std::lock_guard lock(m_mutex);
        m_closed.push_back(stream);
    }
    m_cv.notify_all();
}

void ForwardedAgent::run(std::stop_token stop) {
    while (!stop.stop_requested()) {
        std::pair<int, std::string> job;
        std::vector<int> closed;
        {
            std::unique_lock lock(m_mutex);
            m_cv.wait(lock, stop, [this] { return !m_requests.empty() || !m_closed.empty(); });
            if (stop.stop_requested()) {
                break;
            }
            closed.swap(m_closed);
            if (!m_requests.empty()) {
                job = std::move(m_requests.front());
                m_requests.pop_front();
            } else {
                job.first = -1;
            }
        }
        for (int s : closed) {
            m_connections.erase(s);
        }
        if (job.first < 0) {
            continue;
        }
        auto& conn = m_connections[job.first];
        if (!conn) {
            auto opened = connectAgent(m_source);
            if (auto* c = std::get_if<std::unique_ptr<AgentConnection>>(&opened)) {
                conn = std::move(*c);
            } else {
                ST_INFO("agent", "forwarded agent request not served: {}", std::get<std::string>(opened));
            }
        }
        std::string reply = failureFrame();
        if (conn) {
            AgentReply r = conn->transact(job.second, m_timeout, stop);
            if (r.ok) {
                reply = frame(r.body);
                m_served.fetch_add(1);
            } else {
                ST_INFO("agent", "forwarded agent request failed: {}", r.error);
                m_failed.fetch_add(1);
            }
            if (r.connectionLost) {
                conn.reset();
            }
        } else {
            m_failed.fetch_add(1);
        }
        wipe(job.second);
        {
            std::lock_guard lock(m_mutex);
            m_replies.emplace_back(job.first, std::move(reply));
        }
        if (m_wake) {
            m_wake();
        }
    }
}

}  // namespace st::ssh::agent
