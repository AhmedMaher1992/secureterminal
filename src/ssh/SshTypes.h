#pragma once

#include <string>
#include <string_view>

namespace st::ssh {

// Connection lifecycle. Every state can fall into Closing (on error or on request);
// Closing always ends in Disconnected. See canTransition().
enum class SshState {
    Disconnected,
    Connecting,           // resolving the name and establishing the TCP connection
    TransportEstablished, // TCP is up, SSH library attached
    KeyExchange,          // protocol banner exchange + key exchange
    HostKeyVerification,  // server key received, trust decision pending
    Authenticating,
    Authenticated,
    ChannelOpening,       // session channel, PTY, shell
    Running,
    Closing
};

[[nodiscard]] const char* toString(SshState state) noexcept;
[[nodiscard]] bool canTransition(SshState from, SshState to) noexcept;

enum class SshErrorKind {
    None,
    InvalidConfiguration,
    DnsFailure,
    ConnectionRefused,
    NetworkUnreachable,
    ConnectTimeout,
    HandshakeTimeout,
    AuthTimeout,
    ChannelTimeout,
    HandshakeFailed,     // protocol or algorithm negotiation failure
    HostKeyRejected,     // user declined, or policy rejected an unknown key
    HostKeyChanged,      // stored key differs: rejected
    HostKeyRevoked,
    AuthenticationFailed,
    NoAuthMethods,       // none of our methods is offered by the server
    AuthCancelled,       // user cancelled a credential prompt
    KeyFileError,        // missing/unreadable/invalid private key
    ChannelOpenFailed,
    PtyFailed,
    ShellFailed,
    ConnectionReset,
    ConnectionLost,      // unexpected end of the transport (keepalive timeout, network gone)
    ServerDisconnected,  // server sent a disconnect message
    Cancelled,           // local disconnect request during setup
    LocalBindFailed,     // a local listening socket could not be bound (port in use, not permitted)
    ForwardRejected,     // the server refused a tcpip-forward request (policy, port in use)
    ChannelRefused,      // the server refused a direct-tcpip channel (destination refused/unreachable/prohibited)
    JumpHostFailed,      // a hop of a jump chain failed (the message names the hop)
    Internal
};

[[nodiscard]] const char* toString(SshErrorKind kind) noexcept;

// `message` is a user-facing sentence; `detail` carries the underlying diagnostic
// (library text, Winsock code). Neither may contain credentials.
struct SshError {
    SshErrorKind kind = SshErrorKind::None;
    std::string message;
    std::string detail;

    [[nodiscard]] explicit operator bool() const noexcept { return kind != SshErrorKind::None; }
    [[nodiscard]] std::string describe() const;
};

}  // namespace st::ssh
