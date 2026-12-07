#include "conn/TcpDevice.h"

#include <vector>

namespace st::conn {

namespace net = st::ssh::net;

TcpDevice::TcpDevice(TcpEndpoint endpoint) : m_endpoint(std::move(endpoint)) {}

TcpDevice::~TcpDevice() { close(); }

std::optional<ConnError> TcpDevice::open(std::stop_token stop) {
    net::ConnectOptions options;
    options.host = m_endpoint.host;
    options.port = m_endpoint.port;
    options.timeout = m_endpoint.connectTimeout;
    options.keepalive = true;  // a dead peer is noticed (about 2 minutes) even while the user types nothing
    options.keepaliveInterval = std::chrono::seconds(30);
    options.keepaliveCount = 3;
    auto connected = net::connectTcp(options, stop);
    if (auto* error = std::get_if<ConnError>(&connected)) return *error;
    m_socket = std::move(std::get<net::UniqueSocket>(connected));
    m_waiter.attach(m_socket.get());
    return std::nullopt;
}

StreamDevice::Events TcpDevice::wait(bool wantRead, bool wantWrite, std::chrono::milliseconds timeout) {
    std::vector<net::PollItem> items(1);
    items[0].socket = m_socket.get();
    items[0].wantRead = wantRead;
    items[0].wantWrite = wantWrite;
    m_waiter.setWatching(false);  // the socket is watched through `items` (honouring wantRead)
    const unsigned flags = m_waiter.waitMany(items, timeout);
    Events ev;
    ev.readable = wantRead && (items[0].readable || items[0].failed);
    ev.writable = items[0].writable;
    ev.woken = (flags & net::SocketWaiter::Woken) != 0;
    return ev;
}

std::size_t TcpDevice::read(char* buffer, std::size_t capacity, Io& status, ConnError& error) {
    net::IoStatus io = net::IoStatus::Ok;
    const long n = net::recvSome(m_socket.get(), buffer, capacity, io);
    switch (io) {
        case net::IoStatus::Ok: status = Io::Ok; return n > 0 ? static_cast<std::size_t>(n) : 0;
        case net::IoStatus::WouldBlock: status = Io::WouldBlock; return 0;
        case net::IoStatus::Closed: status = Io::Closed; return 0;
        case net::IoStatus::Error: break;
    }
    status = Io::Error;
    error = ConnError{ConnErrorKind::ConnectionReset, "The connection was reset", "recv failed"};
    return 0;
}

std::size_t TcpDevice::write(const char* data, std::size_t size, Io& status, ConnError& error) {
    net::IoStatus io = net::IoStatus::Ok;
    const long n = net::sendSome(m_socket.get(), data, size, io);
    switch (io) {
        case net::IoStatus::Ok: status = Io::Ok; return n > 0 ? static_cast<std::size_t>(n) : 0;
        case net::IoStatus::WouldBlock: status = Io::WouldBlock; return 0;
        case net::IoStatus::Closed: status = Io::Closed; return 0;
        case net::IoStatus::Error: break;
    }
    status = Io::Error;
    error = ConnError{ConnErrorKind::ConnectionReset, "The connection was reset", "send failed"};
    return 0;
}

void TcpDevice::wake() noexcept { m_waiter.wake(); }

void TcpDevice::close() noexcept {
    m_waiter.detach();
    m_socket.reset();
}

}  // namespace st::conn
