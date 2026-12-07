#include "ssh/agent/AgentBridge.h"

#include "common/Logger.h"
#include "ssh/agent/AgentProtocol.h"

#include <stop_token>
#include <vector>

namespace st::ssh::agent {

namespace {
constexpr const char* kLog = "agent";
}

std::variant<std::unique_ptr<AgentBridge>, std::string> AgentBridge::start(const AgentSource& source,
                                                                          std::chrono::milliseconds requestTimeout) {
    auto connected = connectAgent(source);
    if (auto* e = std::get_if<std::string>(&connected)) {
        return *e;
    }
    auto pair = net::loopbackPair();
    if (!pair) {
        return std::string("cannot create the in-process agent bridge");
    }
    std::unique_ptr<AgentBridge> b(new AgentBridge());
    b->m_source = source;
    b->m_timeout = requestTimeout;
    b->m_agent = std::move(std::get<std::unique_ptr<AgentConnection>>(connected));
    b->m_agentName = b->m_agent->name();
    b->m_libsshEnd = std::move(pair->first);
    b->m_bridgeEnd = std::move(pair->second);
    // libssh's agent code calls recv/send directly and treats "would block" as an error on Windows: blocking, bounded.
    const auto limit = requestTimeout + std::chrono::seconds(5);
    if (!net::setBlocking(b->m_libsshEnd.get(), true) || !net::setIoTimeouts(b->m_libsshEnd.get(), limit) ||
        !net::setBlocking(b->m_bridgeEnd.get(), false)) {
        return std::string("cannot configure the in-process agent bridge");
    }
    AgentBridge* raw = b.get();
    b->m_thread = std::jthread([raw](std::stop_token stop) { raw->run(stop); });
    ST_INFO(kLog, "agent bridge to {} started", raw->m_agentName);
    return b;
}

AgentBridge::~AgentBridge() {
    m_thread.request_stop();
    if (m_thread.joinable()) {
        m_thread.join();
    }
    ST_INFO(kLog, "agent bridge closed: {} requests served, {} refused", m_served.load(), m_refused.load());
}

net::SocketHandle AgentBridge::releaseLibsshSocket() noexcept { return m_libsshEnd.release(); }

namespace {
// Writes all of `data` to a non-blocking socket, waiting for writability; false when the peer is gone or `stop`.
bool sendAll(net::SocketWaiter& waiter, net::SocketHandle socket, const std::string& data, const std::stop_token& stop) {
    std::size_t sent = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (sent < data.size()) {
        net::IoStatus st;
        const long n = net::sendSome(socket, data.data() + sent, data.size() - sent, st);
        if (n > 0) {
            sent += static_cast<std::size_t>(n);
            continue;
        }
        if (st != net::IoStatus::WouldBlock || stop.stop_requested() || std::chrono::steady_clock::now() > deadline) {
            return false;
        }
        std::vector<net::PollItem> items{net::PollItem{socket, false, true}};
        (void)waiter.waitMany(items, std::chrono::milliseconds(50));
    }
    return true;
}
}  // namespace

void AgentBridge::run(std::stop_token stop) {
    net::SocketWaiter waiter;
    std::stop_callback wake(stop, [&waiter] { waiter.wake(); });
    FrameReader reader;
    std::string body;
    std::vector<char> buffer(16384);
    while (!stop.stop_requested()) {
        std::vector<net::PollItem> items{net::PollItem{m_bridgeEnd.get()}};
        (void)waiter.waitMany(items, std::chrono::milliseconds(200));
        if (!items[0].readable) {
            continue;
        }
        net::IoStatus st;
        const long n = net::recvSome(m_bridgeEnd.get(), buffer.data(), buffer.size(), st);
        if (n <= 0) {
            if (st == net::IoStatus::WouldBlock) continue;
            break;  // libssh closed its end (the session was freed)
        }
        reader.append(buffer.data(), static_cast<std::size_t>(n));
        for (;;) {
            const auto status = reader.next(body);
            if (status == FrameReader::Status::NeedMore) break;
            if (status == FrameReader::Status::TooLarge) {
                ST_WARN(kLog, "oversized agent request; closing the bridge");
                return;
            }
            std::string reply;
            if (status == FrameReader::Status::Empty || !isAllowedRequest(static_cast<std::uint8_t>(body[0]))) {
                m_refused.fetch_add(1);
                reply = failureFrame();
            } else {
                if (!m_agent) {
                    auto again = connectAgent(m_source);
                    if (auto* c = std::get_if<std::unique_ptr<AgentConnection>>(&again)) m_agent = std::move(*c);
                }
                AgentReply r;
                if (m_agent) {
                    r = m_agent->transact(body, m_timeout, stop);
                } else {
                    r.error = "the agent is no longer reachable";
                }
                if (r.connectionLost) m_agent.reset();
                if (r.ok) {
                    m_served.fetch_add(1);
                    reply = frame(r.body);
                } else {
                    ST_INFO(kLog, "agent request failed: {}", r.error);
                    reply = failureFrame();
                }
                st::ssh::agent::wipe(body);
            }
            if (!sendAll(waiter, m_bridgeEnd.get(), reply, stop)) {
                return;
            }
        }
    }
}

}  // namespace st::ssh::agent
