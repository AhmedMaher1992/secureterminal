#pragma once

#include <atomic>

#include <chrono>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <variant>
#include <vector>

#include "security/SecureString.h"
#include "ssh/SshConfig.h"
#include "ssh/SshInteraction.h"
#include "ssh/SshTypes.h"
#include "ssh/net/Net.h"

struct ssh_session_struct;
struct ssh_channel_struct;
struct ssh_key_struct;

namespace st::ssh {
namespace agent {
class AgentBridge;
}

class SshChannel;

/// What a channel is used for. All kinds share SshChannel's read/write/EOF/close; only the way they are opened differs.
enum class ChannelKind {
    Session,        // PTY + shell / exec (terminal)
    Sftp,           // "sftp" subsystem (opened by SftpSession through libssh's SFTP API, listed for completeness)
    DirectTcpIp,    // client-initiated forward (local forward, SOCKS, jump hop)
    ForwardedTcpIp, // server-initiated channel for a remote forward
    AgentForward    // server-initiated "auth-agent@openssh.com" channel (agent forwarding)
};

struct TerminalChannelRequest {
    std::string terminalType = "xterm-256color";
    std::uint16_t columns = 80;
    std::uint16_t rows = 24;
    std::string command;  // empty: interactive shell
    std::vector<std::pair<std::string, std::string>> environment;  // "env" requests (the server may refuse each)
    bool forwardAgent = false;
};

class SshChannel;
struct TerminalChannel {
    std::unique_ptr<SshChannel> channel;
    bool agentForwarding = false;              // the server accepted auth-agent-req@openssh.com
    std::vector<std::string> refusedEnvironment;  // names the server did not accept (AcceptEnv)
};
// Public key blob of the server as presented in key exchange.
struct ServerKey {
    std::string type;    // "ssh-ed25519", "ecdsa-sha2-nistp256", "ssh-rsa"
    std::string base64;  // public-key blob, as in known_hosts
    std::string sha256;  // "SHA256:..." calculated from the presented key
    std::string md5;     // "MD5:aa:bb:..." (legacy)
};

enum class AuthStatus { Success, Denied, Partial, Failed };

struct AuthOutcome {
    AuthStatus status = AuthStatus::Denied;
    SshError error;  // set when status == Failed
};

// SHA-256 fingerprint of a public key given as known_hosts type + base64 blob.
[[nodiscard]] std::optional<std::string> sha256Fingerprint(const std::string& keyType, const std::string& base64);

// Reads a private key file's header to tell whether a passphrase is required.
// Returns nullopt if the file cannot be read or is not a recognized private key.
[[nodiscard]] std::optional<bool> privateKeyIsEncrypted(const std::string& utf8Path);
// The same check on a private key's text (at most 1 MiB is meaningful).
[[nodiscard]] std::optional<bool> privateKeyTextIsEncrypted(std::string_view text);

// ssh_init() once per process; every entry point that uses libssh calls it first.
void ensureLibraryInit();

// Version string of the linked libssh.
[[nodiscard]] std::string libraryVersion();

/// One SSH transport connection (TCP socket + SSH handshake + authentication) driven
/// in non-blocking mode. All methods run on the SSH worker thread and return when the
/// operation completes, times out, or the stop token fires, so none of them can block
/// indefinitely or ignore a disconnect request. Several SshChannel objects can be
/// opened over one connection.
class SshConnection {
public:
    SshConnection(net::SocketWaiter& waiter, std::stop_token stop);
    ~SshConnection();
    SshConnection(const SshConnection&) = delete;
    SshConnection& operator=(const SshConnection&) = delete;

    // Hands the connected socket to libssh (it closes it). `trustedKeyTypes` are put first
    // in the host-key algorithm preference so a stored key is the one the server presents.
    [[nodiscard]] std::optional<SshError> attach(net::UniqueSocket socket, const SshSessionConfig& config,
                                                 const std::vector<std::string>& trustedKeyTypes);
    // SSH identification exchange + key exchange.
    [[nodiscard]] std::optional<SshError> handshake(std::chrono::milliseconds timeout);
    [[nodiscard]] std::variant<ServerKey, SshError> serverKey();

    // Probes the server for the authentication methods it accepts ("none" request).
    // The outcome may already be Success on servers that allow it.
    [[nodiscard]] AuthOutcome beginAuthentication(std::chrono::milliseconds timeout, std::vector<AuthMethodKind>& offered);
    [[nodiscard]] AuthOutcome authPassword(const st::security::SecureString& password, std::chrono::milliseconds timeout);
    // `key` is the private-key file content; `passphrase` may be null for unencrypted keys.
    // `needsPassphrase` is set when a wrong/missing passphrase prevented the import.
    [[nodiscard]] AuthOutcome authPublicKey(const std::string& keyFileContent, const st::security::SecureString* passphrase,
                                            std::chrono::milliseconds timeout, bool& badKeyOrPassphrase);
    /// Agent authentication. With `agentSocketPath` libssh talks to that AF_UNIX socket; otherwise (Windows) an
    /// in-process AgentBridge connects libssh to the OpenSSH agent pipe or Pageant (`agentSource`).
    [[nodiscard]] AuthOutcome authAgent(const SshSessionConfig& config, std::chrono::milliseconds timeout);
    [[nodiscard]] AuthOutcome authKeyboardInteractive(SshInteraction& interaction, std::chrono::milliseconds timeout);

    /// Session channel with PTY, optional environment, optional agent forwarding, then shell or exec.
    [[nodiscard]] std::variant<TerminalChannel, SshError> openTerminalChannel(const TerminalChannelRequest& request,
                                                                             std::chrono::milliseconds timeout);
    /// Server-opened "auth-agent@openssh.com" channels accepted since the last call (only after the agent forwarding
    /// request of openTerminalChannel was accepted; at most kMaxAgentChannels open at once).
    [[nodiscard]] std::vector<std::unique_ptr<SshChannel>> takeAgentChannels();
    static constexpr std::size_t kMaxAgentChannels = 16;
    /// Phase 13: how often disconnect() found the socket already closed after ssh_disconnect (0 with libssh 0.11.1).
    [[nodiscard]] static int doubleCloseCount() noexcept { return s_doubleCloses.load(); }
    /// A channel returned by takeAgentChannels() was closed (frees a slot).
    void agentChannelClosed() noexcept;

    [[nodiscard]] bool isConnected() const noexcept;

    // ---- generic channels (Phase 7). All calls are non-blocking-with-deadline like the rest of this class.
    // client-initiated "direct-tcpip" channel to host:port as seen from the server.
    // Non-blocking variant: creates the channel object; the caller drives the open with SshChannel::pollOpen() so many
    // channels can be opening at once on one worker thread. Null if libssh cannot allocate a channel.
    [[nodiscard]] std::unique_ptr<SshChannel> newDirectTcpIp(const std::string& host, std::uint16_t port,
                                                             const std::string& originHost, std::uint16_t originPort);
    [[nodiscard]] std::variant<std::unique_ptr<SshChannel>, SshError> openDirectTcpIp(
        const std::string& host, std::uint16_t port, const std::string& originHost, std::uint16_t originPort,
        std::chrono::milliseconds timeout);
    // "tcpip-forward" global request; returns the port the server bound (relevant when `port` is 0). A refusal is
    // reported as ForwardRejected.
    [[nodiscard]] std::variant<std::uint16_t, SshError> requestRemoteForward(const std::string& bindAddress, std::uint16_t port,
                                                                           std::chrono::milliseconds timeout);
    [[nodiscard]] std::optional<SshError> cancelRemoteForward(const std::string& bindAddress, std::uint16_t port,
                                                              std::chrono::milliseconds timeout);
    // Polls for one server-initiated "forwarded-tcpip" channel. Returns null when none is pending.
    // `listenPort` is the port the server was listening on; `origin` is "address:port" of the remote client.
    [[nodiscard]] std::unique_ptr<SshChannel> acceptForwarded(std::uint16_t& listenPort, std::string& origin);

    // Keeps the transport (a jump-host tunnel) alive for as long as this connection exists; released after the
    // session has been freed.
    void adoptTransport(std::shared_ptr<void> transport) noexcept { m_transport = std::move(transport); }
    // True once the SSH socket reports a pending read or error without data being consumed (peer closed).
    [[nodiscard]] bool transportClosed() const noexcept;
    // SSH_MSG_IGNORE: keeps NAT/firewall state alive. libssh has no request/reply keepalive, so dead
    // peers are detected by TCP keepalive (see net::ConnectOptions) and by write/read errors.
    [[nodiscard]] bool sendKeepalive() noexcept;
    // Classifies the session's current failure (disconnect message, reset, library text).
    [[nodiscard]] SshError describeFailure(SshErrorKind fallback, const std::string& message) const;
    [[nodiscard]] ssh_session_struct* handle() const noexcept { return m_session; }
    // Sends the SSH disconnect message and closes the socket. Idempotent.
    void disconnect() noexcept;

private:
    static std::atomic<int> s_doubleCloses;
    friend class SshChannel;
    struct WaitState {
        bool timedOut = false;
        bool stopped = false;
    };
    template <class F>
    int pump(F&& operation, int againCode, std::chrono::steady_clock::time_point deadline, WaitState& state);
    [[nodiscard]] AuthOutcome finishAuth(int rc, const WaitState& state, const char* what);

    net::SocketWaiter& m_waiter;
    std::stop_token m_stop;
    ssh_session_struct* m_session = nullptr;
    net::UniqueSocket m_pendingSocket;  // until libssh takes the descriptor in ssh_connect
    bool m_agentForwarding = false;
    std::size_t m_agentChannelsOpened = 0;
    std::vector<ssh_channel_struct*> m_newAgentChannels;
    std::unique_ptr<agent::AgentBridge> m_agentBridge;  // declared last: destroyed after libssh released its end
    std::shared_ptr<void> m_transport;
    bool m_connectStarted = false;
};

/// A session channel: PTY, shell, data in/out, resize, EOF and close.
class SshChannel {
public:
    ~SshChannel();
    SshChannel(const SshChannel&) = delete;
    SshChannel& operator=(const SshChannel&) = delete;

    enum class ReadStatus { Data, NoData, Eof, Error };
    // Reads at most `capacity` bytes of (merged) output without blocking.
    [[nodiscard]] ReadStatus read(char* buffer, std::size_t capacity, std::size_t& produced);
    // Writes as much as the remote window allows; returns the number of bytes accepted, or -1 on error.
    [[nodiscard]] long write(const char* data, std::size_t size);
    // Requests a PTY size change. Returns false while the request must be retried (would block).
    [[nodiscard]] bool resize(std::uint16_t columns, std::uint16_t rows, bool& failed);
    [[nodiscard]] bool isEof() const noexcept;
    [[nodiscard]] ChannelKind kind() const noexcept { return m_kind; }
    [[nodiscard]] bool isOpen() const noexcept;
    enum class OpenStatus { Pending, Open, Failed };
    // Drives the open handshake of a channel from SshConnection::newDirectTcpIp; call again while Pending.
    [[nodiscard]] OpenStatus pollOpen(SshError& error);
    // Half-close: tells the peer we will send no more data; reading stays possible.
    void sendEof() noexcept;
    [[nodiscard]] std::optional<int> exitStatus() const noexcept;
    void sendEofAndClose() noexcept;

private:
    friend class SshConnection;
    SshChannel(ssh_channel_struct* channel, ChannelKind kind) noexcept : m_channel(channel), m_kind(kind) {}
    ssh_channel_struct* m_channel = nullptr;
    ChannelKind m_kind = ChannelKind::Session;
    SshConnection* m_connection = nullptr;  // for error descriptions while opening; outlives the channel
    std::string m_openHost;
    std::string m_openOrigin;
    std::uint16_t m_openPort = 0;
    std::uint16_t m_openOriginPort = 0;
};

}  // namespace st::ssh
