#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <stop_token>
#include <string>
#include <string_view>
#include <variant>

#include "ssh/agent/AgentProtocol.h"

namespace st::ssh::agent {

/// One reply, or why there is none. `connectionLost` = the agent connection cannot be used again.
struct AgentReply {
    bool ok = false;
    std::string body;   // reply message (type byte first) when ok
    std::string error;  // for logs and notices; never contains key material
    bool connectionLost = false;
};

/// A connection to the user's agent (one per authentication or per forwarded channel). Not thread-safe: one thread at a
/// time. transact() blocks for at most `timeout` and returns early when `stop` is requested.
class AgentConnection {
public:
    virtual ~AgentConnection() = default;
    [[nodiscard]] virtual AgentReply transact(std::string_view request, std::chrono::milliseconds timeout,
                                              std::stop_token stop) = 0;
    [[nodiscard]] virtual const char* name() const noexcept = 0;
};

/// Opens a connection to the agent described by `source`. The error says which agents were tried.
[[nodiscard]] std::variant<std::unique_ptr<AgentConnection>, std::string> connectAgent(const AgentSource& source);


}  // namespace st::ssh::agent
