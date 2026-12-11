#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <stop_token>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ssh/SshTypes.h"

// Platform socket layer for the SSH transport. This is the only place that touches
// Winsock; a POSIX implementation (poll/getaddrinfo) can replace net/SocketWin.cpp.
namespace st::ssh::net {

using SocketHandle = std::uintptr_t;
inline constexpr SocketHandle kInvalidSocket = ~static_cast<SocketHandle>(0);

// Owns a connected socket; closes it on destruction unless released (libssh takes
// ownership of the descriptor once it is handed over with SSH_OPTIONS_FD).
class UniqueSocket {
public:
    UniqueSocket() noexcept = default;
    explicit UniqueSocket(SocketHandle s) noexcept : m_socket(s) {}
    UniqueSocket(const UniqueSocket&) = delete;
    UniqueSocket& operator=(const UniqueSocket&) = delete;
    UniqueSocket(UniqueSocket&& o) noexcept : m_socket(o.release()) {}
    UniqueSocket& operator=(UniqueSocket&& o) noexcept {
        if (this != &o) {
            reset(o.release());
        }
        return *this;
    }
    ~UniqueSocket() { reset(); }

    [[nodiscard]] SocketHandle get() const noexcept { return m_socket; }
    [[nodiscard]] bool valid() const noexcept { return m_socket != kInvalidSocket; }
    SocketHandle release() noexcept {
        const SocketHandle s = m_socket;
        m_socket = kInvalidSocket;
        return s;
    }
    void reset(SocketHandle s = kInvalidSocket) noexcept;

private:
    SocketHandle m_socket = kInvalidSocket;
};

/// Phase 13: closes a socket and says what happened. NotASocket means the handle was no longer a socket (someone
/// closed it already); nothing is closed then. Used where another library might also close the handle.
enum class CloseResult { Closed, NotASocket, Failed };
[[nodiscard]] CloseResult closeSocketChecked(SocketHandle s, int* error = nullptr) noexcept;

struct ConnectOptions {
    std::string host;  // name or IPv4/IPv6 literal (no brackets)
    std::uint16_t port = 22;
    std::chrono::milliseconds timeout{15000};  // DNS + connect, in total
    bool keepalive = false;
    std::chrono::seconds keepaliveInterval{30};
    int keepaliveCount = 3;
};

// Resolves the name (IPv4 and IPv6) and connects, trying each address in turn.
// Never blocks beyond `timeout` and returns promptly when `stop` is requested.
// The returned socket is non-blocking and has TCP_NODELAY set.
[[nodiscard]] std::variant<UniqueSocket, SshError> connectTcp(const ConnectOptions& options, std::stop_token stop);

enum class IoStatus { Ok, WouldBlock, Closed, Error };

// Non-blocking TCP helpers used by forwarding and the jump bridge (all sockets are non-blocking, TCP_NODELAY).
// `bindAddress` must be an IP literal ("127.0.0.1", "::1", "0.0.0.0", "::"); port 0 lets the OS choose.
[[nodiscard]] std::variant<UniqueSocket, SshError> listenTcp(const std::string& bindAddress, std::uint16_t port, int backlog);
[[nodiscard]] std::uint16_t localPort(SocketHandle socket) noexcept;
// Returns an invalid socket when no connection is pending.
[[nodiscard]] UniqueSocket acceptTcp(SocketHandle listener) noexcept;
[[nodiscard]] long recvSome(SocketHandle socket, char* buffer, std::size_t capacity, IoStatus& status) noexcept;
[[nodiscard]] long sendSome(SocketHandle socket, const char* data, std::size_t size, IoStatus& status) noexcept;
void shutdownSend(SocketHandle socket) noexcept;
// True when the peer has closed or reset the connection (peeks one byte; never consumes data).
[[nodiscard]] bool peerClosed(SocketHandle socket) noexcept;
// Two connected loopback sockets (Winsock has no socketpair).
[[nodiscard]] std::optional<std::pair<UniqueSocket, UniqueSocket>> loopbackPair();
// Aborts a connection with RST semantics (SO_LINGER 0) and closes it.
void abortiveClose(UniqueSocket& socket) noexcept;
// Switches a socket between blocking and non-blocking mode.
[[nodiscard]] bool setBlocking(SocketHandle socket, bool blocking) noexcept;
// Send and receive timeouts of a blocking socket (SO_SNDTIMEO / SO_RCVTIMEO).
[[nodiscard]] bool setIoTimeouts(SocketHandle socket, std::chrono::milliseconds timeout) noexcept;

struct PollItem {
    SocketHandle socket = kInvalidSocket;
    bool wantRead = true;
    bool wantWrite = false;
    bool readable = false;  // data, EOF, error or (for listeners) a pending connection
    bool writable = false;
    bool failed = false;
};

// Waits for socket readability or an explicit wake-up from another thread. Readiness is polled with
// WSAPoll (no WSAEventSelect: registering an event on the socket interferes with libssh's own
// polling of the same descriptor). The wake-up is a datagram sent to a private loopback UDP socket
// that is polled together with the SSH socket, so wake() is never lost and wakes a blocked wait().
class SocketWaiter {
public:
    enum Flags : unsigned { None = 0, Readable = 1, Woken = 2 };

    SocketWaiter();
    ~SocketWaiter();
    SocketWaiter(const SocketWaiter&) = delete;
    SocketWaiter& operator=(const SocketWaiter&) = delete;

    // Starts watching `socket` for readability/close. Does not take ownership.
    void attach(SocketHandle socket) noexcept { m_socket = socket; }
    void detach() noexcept { m_socket = kInvalidSocket; }
    // While false, wait() ignores the socket (used when reading is paused so a readable socket
    // does not turn the wait into a busy loop).
    void setWatching(bool watch) noexcept { m_watch = watch; }
    // Blocks up to `timeout`; returns a combination of Flags (None on timeout).
    [[nodiscard]] unsigned wait(std::chrono::milliseconds timeout);
    // Like wait(), but watches `items` (and the SSH socket, if attached and watched) instead of only one socket.
    // Fills the result flags of every item; returns Readable if the SSH socket is readable, Woken if woken.
    [[nodiscard]] unsigned waitMany(std::vector<PollItem>& items, std::chrono::milliseconds timeout);
    // Thread-safe: makes a concurrent or later wait() return Woken.
    void wake() noexcept;

private:
    SocketHandle m_wakeSocket = kInvalidSocket;  // polled
    SocketHandle m_wakeSender = kInvalidSocket;  // used by wake(); sending on the polled socket would block
    std::uint32_t m_wakePort = 0;  // network byte order, loopback
    std::atomic<SocketHandle> m_socket{kInvalidSocket};
    std::atomic<bool> m_watch{true};
};

}  // namespace st::ssh::net
