#include "forwarding/Socks5.h"

#include <algorithm>
#include <cstdio>

namespace st::forwarding {

namespace {

std::uint8_t byteAt(const std::string& s, std::size_t i) { return static_cast<std::uint8_t>(s[i]); }

std::string ipv4(const std::string& s, std::size_t at) {
    return std::to_string(byteAt(s, at)) + "." + std::to_string(byteAt(s, at + 1)) + "." + std::to_string(byteAt(s, at + 2)) + "." +
           std::to_string(byteAt(s, at + 3));
}

std::string ipv6(const std::string& s, std::size_t at) {
    std::string out;
    for (int i = 0; i < 8; ++i) {
        char group[8];
        std::snprintf(group, sizeof group, "%x", (byteAt(s, at + static_cast<std::size_t>(i) * 2) << 8) | byteAt(s, at + static_cast<std::size_t>(i) * 2 + 1));
        if (i > 0) out += ':';
        out += group;
    }
    return out;
}

bool plausibleDomain(const std::string& host) {
    return !host.empty() && host.size() <= 253 &&
           std::all_of(host.begin(), host.end(), [](unsigned char c) { return c > 0x20 && c < 0x7f; });
}

}  // namespace

std::string Socks5Parser::reply(Reply code) {
    return std::string("\x05", 1) + static_cast<char>(code) + std::string("\x00\x01\x00\x00\x00\x00\x00\x00", 8);
}

Socks5Parser::Status Socks5Parser::fail(std::string why, std::optional<Reply> replyCode) {
    m_stage = Stage::Failed;
    m_error = std::move(why);
    if (replyCode) {
        m_output += reply(*replyCode);
    }
    return Status::Failed;
}

Socks5Parser::Status Socks5Parser::feed(std::string_view data) {
    if (m_stage == Stage::Failed) {
        return Status::Failed;
    }
    if (m_stage == Stage::Done) {
        m_remainder.append(data);
        return Status::Connect;
    }
    m_buffer.append(data);
    if (m_buffer.size() > kMaxHandshakeBytes) {
        return fail("SOCKS5 handshake too long", std::nullopt);
    }
    if (m_stage == Stage::Greeting) {
        if (m_buffer.size() < 2) {
            return Status::NeedMore;
        }
        if (byteAt(m_buffer, 0) != 5) {
            return fail(byteAt(m_buffer, 0) == 4 ? "SOCKS4 is not supported" : "Not a SOCKS5 client", std::nullopt);
        }
        const std::size_t methods = byteAt(m_buffer, 1);
        if (m_buffer.size() < 2 + methods) {
            return Status::NeedMore;
        }
        const bool noAuth = m_buffer.find('\0', 2) != std::string::npos && m_buffer.find('\0', 2) < 2 + methods;
        m_buffer.erase(0, 2 + methods);
        if (!noAuth) {
            m_output += std::string("\x05\xff", 2);
            return fail("The client offers no acceptable authentication method", std::nullopt);
        }
        m_output += std::string("\x05\x00", 2);
        m_stage = Stage::Request;
    }
    // Stage::Request
    if (m_buffer.size() < 4) {
        return m_output.empty() ? Status::NeedMore : Status::Send;
    }
    if (byteAt(m_buffer, 0) != 5) {
        return fail("Invalid SOCKS5 request version", Reply::GeneralFailure);
    }
    if (byteAt(m_buffer, 1) != 1) {
        return fail("Only CONNECT is supported (BIND and UDP ASSOCIATE are not)", Reply::CommandNotSupported);
    }
    const std::uint8_t type = byteAt(m_buffer, 3);
    std::size_t addressLength = 0;
    std::size_t headerLength = 4;
    if (type == 1) {
        addressLength = 4;
    } else if (type == 4) {
        addressLength = 16;
    } else if (type == 3) {
        if (m_buffer.size() < 5) {
            return m_output.empty() ? Status::NeedMore : Status::Send;
        }
        addressLength = byteAt(m_buffer, 4);
        headerLength = 5;
        if (addressLength == 0) {
            return fail("Empty SOCKS5 domain name", Reply::GeneralFailure);
        }
    } else {
        return fail("Unsupported SOCKS5 address type", Reply::AddressTypeNotSupported);
    }
    const std::size_t total = headerLength + addressLength + 2;
    if (m_buffer.size() < total) {
        return m_output.empty() ? Status::NeedMore : Status::Send;
    }
    Request req;
    if (type == 1) {
        req.host = ipv4(m_buffer, headerLength);
    } else if (type == 4) {
        req.host = ipv6(m_buffer, headerLength);
    } else {
        req.host = m_buffer.substr(headerLength, addressLength);
        req.isDomain = true;
        if (!plausibleDomain(req.host)) {
            return fail("Invalid SOCKS5 domain name", Reply::GeneralFailure);
        }
    }
    req.port = static_cast<std::uint16_t>((byteAt(m_buffer, headerLength + addressLength) << 8) | byteAt(m_buffer, headerLength + addressLength + 1));
    if (req.port == 0) {
        return fail("SOCKS5 request for port 0", Reply::GeneralFailure);
    }
    m_request = std::move(req);
    m_remainder = m_buffer.substr(total);
    m_buffer.clear();
    m_stage = Stage::Done;
    return Status::Connect;
}

}  // namespace st::forwarding
