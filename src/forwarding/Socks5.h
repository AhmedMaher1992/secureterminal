#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace st::forwarding {

/// Incremental SOCKS5 server-side parser (RFC 1928, no authentication, CONNECT only).
///
/// Feed bytes as they arrive from the client. The parser never buffers more than kMaxHandshakeBytes, so a hostile
/// client cannot make it grow. SOCKS4, BIND and UDP ASSOCIATE are not supported: they produce "command not supported".
///
///   client -> 05 n methods...        parser -> reply "05 00" (no authentication) or "05 FF"
///   client -> 05 01 00 ATYP addr port  -> Connect request
class Socks5Parser {
public:
    static constexpr std::size_t kMaxHandshakeBytes = 600;

    enum class Reply : std::uint8_t {
        Succeeded = 0,
        GeneralFailure = 1,
        NotAllowed = 2,
        NetworkUnreachable = 3,
        HostUnreachable = 4,
        ConnectionRefused = 5,
        TtlExpired = 6,
        CommandNotSupported = 7,
        AddressTypeNotSupported = 8
    };

    struct Request {
        std::string host;  // IP literal or domain name (no brackets)
        std::uint16_t port = 0;
        bool isDomain = false;
    };

    enum class Status {
        NeedMore,  // feed more bytes
        Send,      // send takeOutput() to the client, then keep feeding
        Connect,   // request() is ready; connect, then send reply(); bytes that followed are in takeRemainder()
        Failed     // protocol error; send takeOutput() (if any) and close
    };

    /// Consumes `data`; call again with more bytes after NeedMore/Send.
    Status feed(std::string_view data);

    [[nodiscard]] std::string takeOutput() { return std::exchange(m_output, {}); }
    [[nodiscard]] const Request& request() const noexcept { return m_request; }
    /// Client bytes that arrived after the request (an eager client); to be forwarded once connected.
    [[nodiscard]] std::string takeRemainder() { return std::exchange(m_remainder, {}); }
    [[nodiscard]] const std::string& error() const noexcept { return m_error; }

    /// The 10-byte reply for `code` (bound address 0.0.0.0:0 as most servers send it).
    [[nodiscard]] static std::string reply(Reply code);

private:
    enum class Stage { Greeting, Request, Done, Failed };
    Status fail(std::string why, std::optional<Reply> reply);

    Stage m_stage = Stage::Greeting;
    std::string m_buffer;
    std::string m_output;
    std::string m_remainder;
    std::string m_error;
    Request m_request;
};

}  // namespace st::forwarding
