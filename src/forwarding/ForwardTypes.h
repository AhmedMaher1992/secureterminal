#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "ssh/SshTypes.h"

namespace st::forwarding {

enum class ForwardKind { Local, Remote, Dynamic };

[[nodiscard]] const char* toString(ForwardKind kind) noexcept;
[[nodiscard]] std::optional<ForwardKind> forwardKindFromString(std::string_view text) noexcept;

/// Configuration of one forwarding rule. This is the persisted shape (no runtime state, no secrets).
///
///   Local   (-L): listen on bindAddress:bindPort here        -> connect to destHost:destPort as seen from the server
///   Remote  (-R): server listens on bindAddress:bindPort     -> connect to destHost:destPort as seen from this machine
///   Dynamic (-D): SOCKS5 proxy on bindAddress:bindPort here  -> destination chosen by each client (destHost unused)
struct ForwardRule {
    std::string id;         // stable identifier (UUID text for saved rules)
    std::string sessionId;  // saved session that owns the rule; empty for ad-hoc rules
    std::string name;
    ForwardKind kind = ForwardKind::Local;
    std::string bindAddress = "127.0.0.1";  // IP literal. Loopback unless allowExternalBind
    std::uint16_t bindPort = 0;             // 0 = let the OS (local) or the server (remote) choose
    std::string destHost;
    std::uint16_t destPort = 0;
    bool enabled = true;             // started together with the session when "start forwarding on connect" is on
    bool allowExternalBind = false;  // explicit opt-in to a non-loopback bind address
    int sortOrder = 0;

    [[nodiscard]] bool operator==(const ForwardRule&) const = default;
};

/// True for 127.0.0.0/8, ::1 and "localhost".
[[nodiscard]] bool isLoopbackAddress(std::string_view address) noexcept;
/// True for IPv4/IPv6 literals (no host names, no brackets).
[[nodiscard]] bool isIpLiteral(std::string_view address) noexcept;

/// Validates untrusted input. Non-loopback binds are rejected unless `allowExternalBind` is set.
[[nodiscard]] std::optional<std::string> validate(const ForwardRule& rule);

/// "127.0.0.1:8080 -> db:5432", "SOCKS5 127.0.0.1:1080", "server localhost:9000 -> localhost:80"
[[nodiscard]] std::string describe(const ForwardRule& rule);

enum class ForwardState { Disabled, Starting, Active, Stopping, Stopped, Failed };

[[nodiscard]] const char* toString(ForwardState state) noexcept;
/// Disabled -> Starting; Starting -> Active | Failed | Stopping; Active -> Stopping | Failed;
/// Stopping -> Stopped | Failed; Stopped | Failed -> Starting | Disabled.
[[nodiscard]] bool canTransition(ForwardState from, ForwardState to) noexcept;

/// Observable runtime status of one rule (never persisted).
struct ForwardStatus {
    ForwardState state = ForwardState::Disabled;
    std::uint16_t boundPort = 0;  // the actual local (Local/Dynamic) or server-side (Remote) port once Active
    std::string boundAddress;
    std::uint32_t activeConnections = 0;
    std::uint64_t totalConnections = 0;
    std::uint64_t rejectedConnections = 0;  // refused because of a limit
    std::uint64_t failedConnections = 0;    // could not be opened (destination refused, etc.)
    std::uint64_t bytesToRemote = 0;
    std::uint64_t bytesFromRemote = 0;
    st::ssh::SshError error;  // set when state == Failed
    std::string lastConnectionError;
};

/// Every resource the forwarding subsystem may consume. Defaults are conservative; see docs/forwarding/architecture.md.
struct ForwardLimits {
    std::uint32_t maxConnectionsPerRule = 64;
    std::uint32_t maxSocksConnections = 128;  // all dynamic rules of one service together
    std::size_t bufferPerDirection = 32 * 1024;
    std::size_t maxTotalBufferedBytes = 16 * 1024 * 1024;
    std::uint32_t maxPendingCommands = 256;
    std::uint32_t maxRules = 64;
    std::chrono::milliseconds socksHandshakeTimeout{10000};
    std::chrono::milliseconds channelOpenTimeout{15000};
    std::chrono::milliseconds requestTimeout{15000};
    std::chrono::milliseconds localConnectTimeout{3000};  // remote forwards: connecting to the local destination

    [[nodiscard]] bool valid() const noexcept {
        return maxConnectionsPerRule > 0 && maxSocksConnections > 0 && bufferPerDirection >= 1024 && maxRules > 0 &&
               maxTotalBufferedBytes >= bufferPerDirection * 2;
    }
};

}  // namespace st::forwarding
