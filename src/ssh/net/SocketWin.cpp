#include <winsock2.h>
#include <ws2tcpip.h>
#include <mstcpip.h>
#include <windows.h>

#include <algorithm>
#include <memory>
#include <mutex>
#include <variant>
#include <vector>

#include "ssh/net/Net.h"

namespace st::ssh::net {

namespace {

void ensureWinsock() {
    static const bool ok = [] {
        WSADATA data;
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    (void)ok;
}

std::string winsockMessage(int code) {
    char buffer[256] = {};
    const DWORD n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                                   static_cast<DWORD>(code), 0, buffer, sizeof buffer, nullptr);
    std::string text(buffer, n);
    while (!text.empty() && (text.back() == '\r' || text.back() == '\n' || text.back() == ' ' || text.back() == '.')) {
        text.pop_back();
    }
    return "Winsock " + std::to_string(code) + (text.empty() ? "" : ": " + text);
}

std::wstring widen(const std::string& s) {
    if (s.empty()) {
        return {};
    }
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

SshError makeError(SshErrorKind kind, std::string message, int code) {
    return SshError{kind, std::move(message), code != 0 ? winsockMessage(code) : std::string{}};
}

SshError classifyConnect(int code, const std::string& host, std::uint16_t port) {
    const std::string target = host + ":" + std::to_string(port);
    switch (code) {
        case WSAECONNREFUSED: return makeError(SshErrorKind::ConnectionRefused, "Connection refused by " + target, code);
        case WSAETIMEDOUT: return makeError(SshErrorKind::ConnectTimeout, "Connection to " + target + " timed out", code);
        case WSAENETUNREACH:
        case WSAEHOSTUNREACH:
        case WSAENETDOWN:
        case WSAEADDRNOTAVAIL: return makeError(SshErrorKind::NetworkUnreachable, "Network or host unreachable: " + target, code);
        case WSAECONNRESET:
        case WSAECONNABORTED: return makeError(SshErrorKind::ConnectionReset, "Connection to " + target + " was reset", code);
        default: return makeError(SshErrorKind::NetworkUnreachable, "Cannot connect to " + target, code);
    }
}

struct EventHandle {
    HANDLE h = nullptr;
    EventHandle() : h(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
    ~EventHandle() {
        if (h != nullptr) {
            CloseHandle(h);
        }
    }
    EventHandle(const EventHandle&) = delete;
    EventHandle& operator=(const EventHandle&) = delete;
};

struct AddrInfoDeleter {
    void operator()(ADDRINFOEXW* p) const noexcept {
        if (p != nullptr) {
            FreeAddrInfoExW(p);
        }
    }
};
using AddrInfoPtr = std::unique_ptr<ADDRINFOEXW, AddrInfoDeleter>;

// Cancellable name resolution. Returns the address list or an error.
std::variant<AddrInfoPtr, SshError> resolve(const ConnectOptions& o, HANDLE cancelEvent,
                                            std::chrono::steady_clock::time_point deadline) {
    ADDRINFOEXW hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    EventHandle done;
    OVERLAPPED ov{};
    ov.hEvent = done.h;
    HANDLE lookup = nullptr;
    ADDRINFOEXW* raw = nullptr;
    const std::wstring name = widen(o.host);
    const std::wstring service = std::to_wstring(o.port);

    int rc = GetAddrInfoExW(name.c_str(), service.c_str(), NS_ALL, nullptr, &hints, &raw, nullptr, &ov, nullptr, &lookup);
    if (rc == WSA_IO_PENDING) {
        bool cancelled = false;
        bool timedOut = false;
        for (;;) {
            const auto now = std::chrono::steady_clock::now();
            const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
            if (remaining.count() <= 0) {
                timedOut = true;
                break;
            }
            HANDLE handles[2] = {done.h, cancelEvent};
            const DWORD w = WaitForMultipleObjects(2, handles, FALSE, static_cast<DWORD>(std::min<long long>(remaining.count(), 200)));
            if (w == WAIT_OBJECT_0) {
                break;
            }
            if (w == WAIT_OBJECT_0 + 1) {
                cancelled = true;
                break;
            }
        }
        if (cancelled || timedOut) {
            GetAddrInfoExCancel(&lookup);
            WaitForSingleObject(done.h, 5000);  // the completion is signalled after a cancel
            if (raw != nullptr) {
                FreeAddrInfoExW(raw);
            }
            if (cancelled) {
                return SshError{SshErrorKind::Cancelled, "Connection cancelled", {}};
            }
            return SshError{SshErrorKind::DnsFailure, "DNS lookup of " + o.host + " timed out", {}};
        }
        rc = GetAddrInfoExOverlappedResult(&ov);
    }
    if (rc != 0) {
        if (raw != nullptr) {
            FreeAddrInfoExW(raw);
        }
        return makeError(SshErrorKind::DnsFailure, "Cannot resolve host name " + o.host, rc);
    }
    if (raw == nullptr) {
        return SshError{SshErrorKind::DnsFailure, "No addresses found for " + o.host, {}};
    }
    return AddrInfoPtr(raw);
}

void configureSocket(SOCKET s, const ConnectOptions& o) {
    BOOL on = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&on), sizeof on);
    if (o.keepalive) {
        tcp_keepalive ka{};
        ka.onoff = 1;
        ka.keepalivetime = static_cast<ULONG>(o.keepaliveInterval.count() * 1000);
        ka.keepaliveinterval = static_cast<ULONG>(o.keepaliveInterval.count() * 1000);
        DWORD returned = 0;
        WSAIoctl(s, SIO_KEEPALIVE_VALS, &ka, sizeof ka, nullptr, 0, &returned, nullptr, nullptr);
        // Probe count (Windows 10 1703+); older systems keep their fixed count.
        const int count = o.keepaliveCount;
        setsockopt(s, IPPROTO_TCP, 16 /* TCP_KEEPCNT */, reinterpret_cast<const char*>(&count), sizeof count);
    }
}

}  // namespace

CloseResult closeSocketChecked(SocketHandle s, int* error) noexcept {
    // Ask first whether it is still a socket: closing a handle that was closed elsewhere could hit a handle that the
    // system has meanwhile given to another socket.
    int type = 0;
    int length = sizeof type;
    if (::getsockopt(static_cast<SOCKET>(s), SOL_SOCKET, SO_TYPE, reinterpret_cast<char*>(&type), &length) != 0) {
        const int e = WSAGetLastError();
        if (error != nullptr) *error = e;
        if (e == WSAENOTSOCK) return CloseResult::NotASocket;
    }
    if (::closesocket(static_cast<SOCKET>(s)) != 0) {
        const int e = WSAGetLastError();
        if (error != nullptr) *error = e;
        return e == WSAENOTSOCK ? CloseResult::NotASocket : CloseResult::Failed;
    }
    return CloseResult::Closed;
}

void UniqueSocket::reset(SocketHandle s) noexcept {
    if (m_socket != kInvalidSocket) {
        closesocket(static_cast<SOCKET>(m_socket));
    }
    m_socket = s;
}

std::variant<UniqueSocket, SshError> connectTcp(const ConnectOptions& o, std::stop_token stop) {
    ensureWinsock();
    const auto deadline = std::chrono::steady_clock::now() + o.timeout;

    EventHandle cancel;
    std::stop_callback onStop(stop, [&] { SetEvent(cancel.h); });

    auto resolved = resolve(o, cancel.h, deadline);
    if (auto* err = std::get_if<SshError>(&resolved)) {
        return *err;
    }
    AddrInfoPtr list = std::move(std::get<AddrInfoPtr>(resolved));

    std::vector<const ADDRINFOEXW*> addrs;
    for (const ADDRINFOEXW* a = list.get(); a != nullptr; a = a->ai_next) {
        if (a->ai_family == AF_INET || a->ai_family == AF_INET6) {
            addrs.push_back(a);
        }
    }
    SshError last{SshErrorKind::NetworkUnreachable, "No usable address for " + o.host, {}};

    for (std::size_t i = 0; i < addrs.size(); ++i) {
        const ADDRINFOEXW* a = addrs[i];
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            return SshError{SshErrorKind::ConnectTimeout, "Connection to " + o.host + ":" + std::to_string(o.port) + " timed out", {}};
        }
        // Leave time for the remaining addresses, but never less than 2 s per attempt.
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
        const auto left = static_cast<long long>(addrs.size() - i);
        const auto attemptBudget = std::chrono::milliseconds(std::max<long long>(2000, remaining.count() / left));
        const auto attemptDeadline = now + std::min(attemptBudget, remaining);

        UniqueSocket sock(static_cast<SocketHandle>(WSASocketW(a->ai_family, SOCK_STREAM, IPPROTO_TCP, nullptr, 0, WSA_FLAG_NO_HANDLE_INHERIT)));
        if (!sock.valid() || sock.get() == static_cast<SocketHandle>(INVALID_SOCKET)) {
            sock.release();
            last = makeError(SshErrorKind::NetworkUnreachable, "Cannot create a socket", WSAGetLastError());
            continue;
        }
        const SOCKET s = static_cast<SOCKET>(sock.get());
        WSAEVENT ev = WSACreateEvent();
        WSAEventSelect(s, ev, FD_CONNECT);
        int result = connect(s, a->ai_addr, static_cast<int>(a->ai_addrlen));
        int error = 0;
        if (result == SOCKET_ERROR) {
            error = WSAGetLastError();
        }
        bool connected = result == 0;
        bool cancelled = false;
        if (!connected && error == WSAEWOULDBLOCK) {
            error = 0;
            for (;;) {
                const auto t = std::chrono::steady_clock::now();
                if (t >= attemptDeadline) {
                    error = WSAETIMEDOUT;
                    break;
                }
                const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(attemptDeadline - t).count();
                HANDLE handles[2] = {ev, cancel.h};
                const DWORD w = WaitForMultipleObjects(2, handles, FALSE, static_cast<DWORD>(std::min<long long>(ms, 200)));
                if (w == WAIT_OBJECT_0 + 1) {
                    cancelled = true;
                    break;
                }
                if (w == WAIT_OBJECT_0) {
                    WSANETWORKEVENTS ne{};
                    WSAEnumNetworkEvents(s, ev, &ne);
                    error = ne.iErrorCode[FD_CONNECT_BIT];
                    connected = error == 0;
                    break;
                }
            }
        }
        WSAEventSelect(s, nullptr, 0);
        WSACloseEvent(ev);
        if (cancelled) {
            return SshError{SshErrorKind::Cancelled, "Connection cancelled", {}};
        }
        if (connected) {
            configureSocket(s, o);
            return sock;
        }
        last = classifyConnect(error, o.host, o.port);
    }
    return last;
}

// ---------------------------------------------------------------- waiter

SocketWaiter::SocketWaiter() {
    ensureWinsock();
    SOCKET s = WSASocketW(AF_INET, SOCK_DGRAM, IPPROTO_UDP, nullptr, 0, WSA_FLAG_NO_HANDLE_INHERIT);
    if (s == INVALID_SOCKET) {
        return;
    }
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int len = sizeof a;
    if (bind(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || getsockname(s, reinterpret_cast<sockaddr*>(&a), &len) != 0) {
        closesocket(s);
        return;
    }
    u_long nonBlocking = 1;
    ioctlsocket(s, FIONBIO, &nonBlocking);
    SOCKET sender = WSASocketW(AF_INET, SOCK_DGRAM, IPPROTO_UDP, nullptr, 0, WSA_FLAG_NO_HANDLE_INHERIT);
    if (sender == INVALID_SOCKET) {
        closesocket(s);
        return;
    }
    m_wakeSocket = static_cast<SocketHandle>(s);
    m_wakeSender = static_cast<SocketHandle>(sender);
    m_wakePort = a.sin_port;
}

SocketWaiter::~SocketWaiter() {
    if (m_wakeSender != kInvalidSocket) {
        closesocket(static_cast<SOCKET>(m_wakeSender));
    }
    if (m_wakeSocket != kInvalidSocket) {
        closesocket(static_cast<SOCKET>(m_wakeSocket));
    }
}

unsigned SocketWaiter::wait(std::chrono::milliseconds timeout) {
    WSAPOLLFD fds[2] = {};
    int count = 0;
    const SocketHandle tcp = m_watch.load() ? m_socket.load() : kInvalidSocket;
    if (tcp != kInvalidSocket) {
        fds[count].fd = static_cast<SOCKET>(tcp);
        fds[count].events = POLLRDNORM;
        ++count;
    }
    const int wakeIndex = count;
    if (m_wakeSocket != kInvalidSocket) {
        fds[count].fd = static_cast<SOCKET>(m_wakeSocket);
        fds[count].events = POLLRDNORM;
        ++count;
    }
    const int ms = static_cast<int>(std::clamp<long long>(timeout.count(), 0, 60000));
    if (count == 0) {
        Sleep(static_cast<DWORD>(ms));
        return None;
    }
    const int ready = WSAPoll(fds, static_cast<ULONG>(count), ms);
    unsigned flags = None;
    if (ready <= 0) {
        return flags;
    }
    if (tcp != kInvalidSocket && fds[0].revents != 0) {
        flags |= Readable;  // data, EOF or error: the owner finds out by reading
    }
    if (m_wakeSocket != kInvalidSocket && fds[wakeIndex].revents != 0) {
        char drain[64];
        while (recv(static_cast<SOCKET>(m_wakeSocket), drain, sizeof drain, 0) > 0) {
        }
        flags |= Woken;
    }
    return flags;
}

void SocketWaiter::wake() noexcept {
    if (m_wakeSender == kInvalidSocket) {
        return;
    }
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = static_cast<u_short>(m_wakePort);
    const char b = 1;
    // A separate socket: sending on the socket that another thread is polling blocks until the poll ends.
    sendto(static_cast<SOCKET>(m_wakeSender), &b, 1, 0, reinterpret_cast<sockaddr*>(&a), sizeof a);
}

unsigned SocketWaiter::waitMany(std::vector<PollItem>& items, std::chrono::milliseconds timeout) {
    std::vector<WSAPOLLFD> fds;
    fds.reserve(items.size() + 2);
    for (const PollItem& item : items) {
        WSAPOLLFD f{};
        f.fd = static_cast<SOCKET>(item.socket);
        f.events = static_cast<SHORT>((item.wantRead ? POLLRDNORM : 0) | (item.wantWrite ? POLLWRNORM : 0));
        fds.push_back(f);
    }
    const SocketHandle tcp = m_watch.load() ? m_socket.load() : kInvalidSocket;
    std::size_t tcpIndex = fds.size();
    if (tcp != kInvalidSocket) {
        WSAPOLLFD f{};
        f.fd = static_cast<SOCKET>(tcp);
        f.events = POLLRDNORM;
        fds.push_back(f);
    }
    const std::size_t wakeIndex = fds.size();
    if (m_wakeSocket != kInvalidSocket) {
        WSAPOLLFD f{};
        f.fd = static_cast<SOCKET>(m_wakeSocket);
        f.events = POLLRDNORM;
        fds.push_back(f);
    }
    const int ms = static_cast<int>(std::clamp<long long>(timeout.count(), 0, 60000));
    for (PollItem& item : items) {
        item.readable = item.writable = item.failed = false;
    }
    if (fds.empty()) {
        Sleep(static_cast<DWORD>(ms));
        return None;
    }
    const int ready = WSAPoll(fds.data(), static_cast<ULONG>(fds.size()), ms);
    unsigned flags = None;
    if (ready <= 0) {
        return flags;
    }
    for (std::size_t i = 0; i < items.size(); ++i) {
        const SHORT r = fds[i].revents;
        items[i].readable = (r & (POLLRDNORM | POLLHUP | POLLERR)) != 0;
        items[i].writable = (r & POLLWRNORM) != 0;
        items[i].failed = (r & (POLLERR | POLLNVAL)) != 0;
    }
    if (tcp != kInvalidSocket && fds[tcpIndex].revents != 0) {
        flags |= Readable;
    }
    if (m_wakeSocket != kInvalidSocket && fds[wakeIndex].revents != 0) {
        char drain[64];
        while (recv(static_cast<SOCKET>(m_wakeSocket), drain, sizeof drain, 0) > 0) {
        }
        flags |= Woken;
    }
    return flags;
}

// ---------------------------------------------------------------- TCP helpers

namespace {

void makeNonBlockingNoDelay(SOCKET s) noexcept {
    u_long nonBlocking = 1;
    ioctlsocket(s, FIONBIO, &nonBlocking);
    BOOL on = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&on), sizeof on);
}

}  // namespace

std::variant<UniqueSocket, SshError> listenTcp(const std::string& bindAddress, std::uint16_t port, int backlog) {
    ensureWinsock();
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    hints.ai_flags = AI_PASSIVE | AI_NUMERICHOST | AI_NUMERICSERV;
    addrinfo* raw = nullptr;
    const std::string service = std::to_string(port);
    if (getaddrinfo(bindAddress.c_str(), service.c_str(), &hints, &raw) != 0 || raw == nullptr) {
        return SshError{SshErrorKind::InvalidConfiguration, "Invalid bind address: " + bindAddress, {}};
    }
    std::unique_ptr<addrinfo, decltype(&freeaddrinfo)> guard(raw, freeaddrinfo);
    SOCKET s = WSASocketW(raw->ai_family, raw->ai_socktype, raw->ai_protocol, nullptr, 0, WSA_FLAG_NO_HANDLE_INHERIT);
    if (s == INVALID_SOCKET) {
        return makeError(SshErrorKind::Internal, "Cannot create a listening socket", WSAGetLastError());
    }
    UniqueSocket socket{static_cast<SocketHandle>(s)};
    // Never SO_REUSEADDR on Windows: it would let another process steal the port. Exclusive use instead.
    BOOL exclusive = TRUE;
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof exclusive);
    if (bind(s, raw->ai_addr, static_cast<int>(raw->ai_addrlen)) != 0) {
        const int code = WSAGetLastError();
        const std::string where = bindAddress + ":" + service;
        if (code == WSAEADDRINUSE || code == WSAEACCES) {
            return makeError(SshErrorKind::LocalBindFailed, "Local bind failed: " + where + " is already in use or not permitted", code);
        }
        return makeError(SshErrorKind::LocalBindFailed, "Local bind failed: " + where, code);
    }
    if (listen(s, backlog) != 0) {
        return makeError(SshErrorKind::LocalBindFailed, "Cannot listen on " + bindAddress, WSAGetLastError());
    }
    u_long nonBlocking = 1;
    ioctlsocket(s, FIONBIO, &nonBlocking);
    return socket;
}

std::uint16_t localPort(SocketHandle socket) noexcept {
    sockaddr_storage address{};
    int length = sizeof address;
    if (getsockname(static_cast<SOCKET>(socket), reinterpret_cast<sockaddr*>(&address), &length) != 0) {
        return 0;
    }
    if (address.ss_family == AF_INET6) {
        return ntohs(reinterpret_cast<sockaddr_in6*>(&address)->sin6_port);
    }
    return ntohs(reinterpret_cast<sockaddr_in*>(&address)->sin_port);
}

UniqueSocket acceptTcp(SocketHandle listener) noexcept {
    const SOCKET s = accept(static_cast<SOCKET>(listener), nullptr, nullptr);
    if (s == INVALID_SOCKET) {
        return {};
    }
    makeNonBlockingNoDelay(s);
    SetHandleInformation(reinterpret_cast<HANDLE>(s), HANDLE_FLAG_INHERIT, 0);
    return UniqueSocket{static_cast<SocketHandle>(s)};
}

namespace {
IoStatus classify(int error) noexcept {
    switch (error) {
        case WSAEWOULDBLOCK: return IoStatus::WouldBlock;
        case WSAECONNRESET:
        case WSAECONNABORTED:
        case WSAESHUTDOWN: return IoStatus::Closed;
        default: return IoStatus::Error;
    }
}
}  // namespace

long recvSome(SocketHandle socket, char* buffer, std::size_t capacity, IoStatus& status) noexcept {
    const int n = recv(static_cast<SOCKET>(socket), buffer, static_cast<int>(std::min<std::size_t>(capacity, 1 << 20)), 0);
    if (n > 0) {
        status = IoStatus::Ok;
        return n;
    }
    status = n == 0 ? IoStatus::Closed : classify(WSAGetLastError());
    return 0;
}

long sendSome(SocketHandle socket, const char* data, std::size_t size, IoStatus& status) noexcept {
    const int n = send(static_cast<SOCKET>(socket), data, static_cast<int>(std::min<std::size_t>(size, 1 << 20)), 0);
    if (n >= 0) {
        status = n > 0 ? IoStatus::Ok : IoStatus::WouldBlock;
        return n;
    }
    status = classify(WSAGetLastError());
    return 0;
}

void shutdownSend(SocketHandle socket) noexcept { shutdown(static_cast<SOCKET>(socket), SD_SEND); }

bool peerClosed(SocketHandle socket) noexcept {
    // libssh may leave the descriptor in blocking mode, so only peek once poll says something is pending.
    WSAPOLLFD f{};
    f.fd = static_cast<SOCKET>(socket);
    f.events = POLLRDNORM;
    if (WSAPoll(&f, 1, 0) <= 0) {
        return false;
    }
    if ((f.revents & (POLLHUP | POLLERR | POLLNVAL)) != 0) {
        return true;
    }
    char byte = 0;
    const int n = recv(static_cast<SOCKET>(socket), &byte, 1, MSG_PEEK);
    return n == 0 || (n < 0 && WSAGetLastError() != WSAEWOULDBLOCK);
}

std::optional<std::pair<UniqueSocket, UniqueSocket>> loopbackPair() {
    auto listener = listenTcp("127.0.0.1", 0, 1);
    if (std::holds_alternative<SshError>(listener)) {
        return std::nullopt;
    }
    UniqueSocket server = std::move(std::get<UniqueSocket>(listener));
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(localPort(server.get()));
    SOCKET c = WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0, WSA_FLAG_NO_HANDLE_INHERIT);
    if (c == INVALID_SOCKET) {
        return std::nullopt;
    }
    UniqueSocket client{static_cast<SocketHandle>(c)};
    if (connect(c, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
        return std::nullopt;
    }
    // The listener is non-blocking and the connection is already completed on loopback; poll briefly for accept().
    // Any local process could connect to the ephemeral listener first: only the connection whose remote end is our own
    // client socket is accepted, everything else is closed (the pair carries jump-host traffic and agent requests).
    sockaddr_in mine{};
    int mineLen = sizeof mine;
    if (getsockname(c, reinterpret_cast<sockaddr*>(&mine), &mineLen) != 0) {
        return std::nullopt;
    }
    UniqueSocket peer;
    for (int i = 0; i < 200 && !peer.valid(); ++i) {
        UniqueSocket candidate = acceptTcp(server.get());
        if (!candidate.valid()) {
            Sleep(1);
            continue;
        }
        sockaddr_in theirs{};
        int theirsLen = sizeof theirs;
        if (getpeername(static_cast<SOCKET>(candidate.get()), reinterpret_cast<sockaddr*>(&theirs), &theirsLen) == 0 &&
            theirs.sin_port == mine.sin_port && theirs.sin_addr.s_addr == mine.sin_addr.s_addr) {
            peer = std::move(candidate);
        }  // else: a foreign connection; closed when `candidate` goes out of scope
    }
    if (!peer.valid()) {
        return std::nullopt;
    }
    makeNonBlockingNoDelay(c);
    return std::make_pair(std::move(client), std::move(peer));
}

bool setBlocking(SocketHandle socket, bool blocking) noexcept {
    u_long nonBlocking = blocking ? 0 : 1;
    return ioctlsocket(static_cast<SOCKET>(socket), FIONBIO, &nonBlocking) == 0;
}

bool setIoTimeouts(SocketHandle socket, std::chrono::milliseconds timeout) noexcept {
    const DWORD ms = static_cast<DWORD>(std::max<long long>(1, timeout.count()));
    const auto s = static_cast<SOCKET>(socket);
    return setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&ms), sizeof ms) == 0 &&
           setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&ms), sizeof ms) == 0;
}

void abortiveClose(UniqueSocket& socket) noexcept {
    if (!socket.valid()) {
        return;
    }
    linger l{1, 0};
    setsockopt(static_cast<SOCKET>(socket.get()), SOL_SOCKET, SO_LINGER, reinterpret_cast<const char*>(&l), sizeof l);
    socket.reset();
}

}  // namespace st::ssh::net