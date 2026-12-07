#pragma once

#include <memory>

#include "conn/ConnConfig.h"
#include "conn/StreamDevice.h"
#include "ssh/net/Net.h"

namespace st::conn {

/// A TCP connection for Telnet and raw TCP: IPv4 and IPv6 (every resolved address is tried in turn), a total connect
/// timeout, TCP keepalive, non-blocking I/O and a wake-up socket (st::ssh::net).
class TcpDevice final : public StreamDevice {
public:
    explicit TcpDevice(TcpEndpoint endpoint);
    ~TcpDevice() override;

    [[nodiscard]] std::optional<ConnError> open(std::stop_token stop) override;
    [[nodiscard]] Events wait(bool wantRead, bool wantWrite, std::chrono::milliseconds timeout) override;
    [[nodiscard]] std::size_t read(char* buffer, std::size_t capacity, Io& status, ConnError& error) override;
    [[nodiscard]] std::size_t write(const char* data, std::size_t size, Io& status, ConnError& error) override;
    void wake() noexcept override;
    void close() noexcept override;

private:
    TcpEndpoint m_endpoint;
    st::ssh::net::SocketWaiter m_waiter;
    st::ssh::net::UniqueSocket m_socket;
};

}  // namespace st::conn
