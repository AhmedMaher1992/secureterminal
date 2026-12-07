#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ssh/SshTypes.h"
#include "ssh/agent/AgentProtocol.h"

namespace st::ssh {

enum class AuthMethodKind { Password, PublicKey, KeyboardInteractive, Agent };

[[nodiscard]] std::string_view toString(AuthMethodKind kind) noexcept;

// One authentication method to try, in configured order. Secrets never live here:
// passwords and passphrases are supplied through SshInteraction / SshCredentials.
struct AuthMethod {
    AuthMethodKind kind = AuthMethodKind::Password;
    std::string privateKeyPath;  // PublicKey only (UTF-8)
};

/// One intermediate SSH server of a ProxyJump chain. Every hop is a real SSH server: it is connected,
/// host-key verified and authenticated on its own. credentialRef / savedSessionId are opaque references; no
/// secret ever lives here.
struct JumpHop {
    std::string host;
    std::uint16_t port = 22;
    std::string username;
    std::vector<AuthMethod> authMethods;  // empty = the default order (agent, keyboard-interactive, password)
    std::string savedSessionId;           // saved session this hop was resolved from (credentials come from it)
    std::string credentialRef;            // opaque credential-store reference
};

// What to do with a host key that is not in the store.
enum class HostKeyPolicy {
    Ask,        // ask the user (default)
    AcceptNew,  // trust on first use: store unknown keys silently; changed keys are still rejected
    Strict      // reject unknown keys without asking
};

struct KeepaliveConfig {
    bool enabled = true;
    std::chrono::seconds interval{30};  // idle time before the first probe and between probes
    int countMax = 3;                   // unanswered probes before the peer is considered dead
};

struct TimeoutConfig {
    std::chrono::milliseconds connect{15000};    // DNS + TCP
    std::chrono::milliseconds handshake{20000};  // banner + key exchange
    std::chrono::milliseconds authentication{60000};  // per automatic attempt; prompts wait for the user
    std::chrono::milliseconds channel{15000};    // channel open + PTY + shell
};

// Everything needed to start one SSH terminal session. Fields marked "reserved" are
// part of the data model for later phases and are not acted on yet.
struct SshSessionConfig {
    std::string host;
    std::uint16_t port = 22;
    std::string username;
    std::vector<AuthMethod> authMethods = {{AuthMethodKind::Agent, {}},
                                           {AuthMethodKind::KeyboardInteractive, {}},
                                           {AuthMethodKind::Password, {}}};
    HostKeyPolicy hostKeyPolicy = HostKeyPolicy::Ask;
    std::string terminalType = "xterm-256color";
    std::uint16_t columns = 80;
    std::uint16_t rows = 24;
    KeepaliveConfig keepalive;
    TimeoutConfig timeouts;
    std::string agentSocketPath;  // AF_UNIX socket of an SSH agent (takes precedence when set)
    agent::AgentSource agentSource;  // Windows: OpenSSH agent pipe / Pageant / a named pipe (Phase 9)
    bool forwardAgent = false;    // agent forwarding for the terminal channel; opt-in per session (Phase 9)
    std::string startupCommand;   // reserved (exec instead of shell)
    bool compression = false;     // reserved
    std::vector<std::pair<std::string, std::string>> environment;  // reserved (SSH "env" requests)
    std::string proxy;            // reserved
    std::vector<JumpHop> jumpChain;  // ProxyJump hops in connection order (empty = direct)
    std::string recordOutputPath; // diagnostics: raw server output is written here when non-empty
};

// Validates untrusted input (CLI, URI, dialog). Returns an error message or nullopt.
[[nodiscard]] std::optional<std::string> validate(const SshSessionConfig& config);
[[nodiscard]] bool isValidHostName(const std::string& host);
[[nodiscard]] bool isValidUserName(const std::string& user);
[[nodiscard]] bool isValidTerminalType(const std::string& term);

/// Parses an OpenSSH ProxyJump value ([user@]host[:port][,...], ssh://user@host:port, bracketed IPv6) into hops.
/// "none" yields an empty chain. Returns an error message when a hop is malformed.
[[nodiscard]] std::optional<std::string> parseProxyJump(const std::string& value, std::vector<JumpHop>& out,
                                                         const std::string& defaultUser = {});
[[nodiscard]] std::string toProxyJump(const std::vector<JumpHop>& hops);
inline constexpr std::size_t kMaxJumpHops = 8;

// Display form: user@host[:port] (IPv6 hosts in brackets when a port is shown).
[[nodiscard]] std::string displayName(const SshSessionConfig& config);

}  // namespace st::ssh
