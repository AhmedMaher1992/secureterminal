#include "forwarding/ForwardTypes.h"

#include <algorithm>
#include <cctype>

#include "ssh/SshConfig.h"

namespace st::forwarding {

const char* toString(ForwardKind kind) noexcept {
    switch (kind) {
        case ForwardKind::Local: return "local";
        case ForwardKind::Remote: return "remote";
        case ForwardKind::Dynamic: return "dynamic";
    }
    return "?";
}

std::optional<ForwardKind> forwardKindFromString(std::string_view text) noexcept {
    if (text == "local") return ForwardKind::Local;
    if (text == "remote") return ForwardKind::Remote;
    if (text == "dynamic") return ForwardKind::Dynamic;
    return std::nullopt;
}

namespace {

bool isDecimalByte(std::string_view s) {
    if (s.empty() || s.size() > 3 || !std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; })) return false;
    return std::stoi(std::string(s)) <= 255;
}

bool isIpv4(std::string_view s) {
    int parts = 0;
    std::size_t start = 0;
    while (true) {
        const auto dot = s.find('.', start);
        const auto part = s.substr(start, dot == std::string_view::npos ? std::string_view::npos : dot - start);
        if (!isDecimalByte(part)) return false;
        ++parts;
        if (dot == std::string_view::npos) break;
        start = dot + 1;
    }
    return parts == 4;
}

bool isIpv6(std::string_view s) {
    if (s.find(':') == std::string_view::npos || s.size() < 2 || s.size() > 45) return false;
    int colons = 0;
    bool doubleColon = false;
    for (std::size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (c == ':') {
            ++colons;
            if (i + 1 < s.size() && s[i + 1] == ':') {
                if (doubleColon) return false;
                doubleColon = true;
            }
        } else if (!std::isxdigit(static_cast<unsigned char>(c)) && c != '.') {
            return false;
        }
    }
    return colons >= 2 && colons <= 8;
}

}  // namespace

bool isIpLiteral(std::string_view address) noexcept { return isIpv4(address) || isIpv6(address); }

bool isLoopbackAddress(std::string_view a) noexcept {
    if (a == "localhost" || a == "::1") return true;
    if (a.rfind("127.", 0) == 0) return isIpv4(a);
    return false;
}

std::optional<std::string> validate(const ForwardRule& r) {
    if (r.name.size() > 200 || std::any_of(r.name.begin(), r.name.end(), [](unsigned char c) { return c < 0x20; })) {
        return "Invalid rule name";
    }
    const bool remote = r.kind == ForwardKind::Remote;
    // "" / "localhost" / "*" are meaningful to the server for remote rules (OpenSSH semantics); local binds need a literal.
    const bool remoteSpecial = remote && (r.bindAddress.empty() || r.bindAddress == "localhost" || r.bindAddress == "*");
    if (!remoteSpecial && !isIpLiteral(r.bindAddress)) {
        return "The bind address must be an IP address (for example 127.0.0.1 or ::1)";
    }
    const bool exposed = remote ? (r.bindAddress == "*" || (!r.bindAddress.empty() && !isLoopbackAddress(r.bindAddress)))
                                : !isLoopbackAddress(r.bindAddress);
    if (exposed && !r.allowExternalBind) {
        return "Binding to a non-loopback address exposes the port to the network; it must be enabled explicitly";
    }
    if (r.kind == ForwardKind::Dynamic) {
        if (!r.destHost.empty() || r.destPort != 0) {
            return "A dynamic (SOCKS) forward has no fixed destination";
        }
        return std::nullopt;
    }
    if (!st::ssh::isValidHostName(r.destHost)) {
        return "Invalid destination host";
    }
    if (r.destPort == 0) {
        return "Invalid destination port (1-65535)";
    }
    return std::nullopt;
}

std::string describe(const ForwardRule& r) {
    const auto endpoint = [](const std::string& host, std::uint16_t port) {
        const std::string h = host.find(':') != std::string::npos ? "[" + host + "]" : host;
        return h + ":" + std::to_string(port);
    };
    switch (r.kind) {
        case ForwardKind::Local: return endpoint(r.bindAddress, r.bindPort) + " -> " + endpoint(r.destHost, r.destPort);
        case ForwardKind::Remote:
            return "server " + endpoint(r.bindAddress.empty() ? "localhost" : r.bindAddress, r.bindPort) + " -> " +
                   endpoint(r.destHost, r.destPort);
        case ForwardKind::Dynamic: return "SOCKS5 " + endpoint(r.bindAddress, r.bindPort);
    }
    return {};
}

const char* toString(ForwardState state) noexcept {
    switch (state) {
        case ForwardState::Disabled: return "Disabled";
        case ForwardState::Starting: return "Starting";
        case ForwardState::Active: return "Active";
        case ForwardState::Stopping: return "Stopping";
        case ForwardState::Stopped: return "Stopped";
        case ForwardState::Failed: return "Failed";
    }
    return "?";
}

bool canTransition(ForwardState from, ForwardState to) noexcept {
    using S = ForwardState;
    switch (from) {
        case S::Disabled: return to == S::Starting;
        case S::Starting: return to == S::Active || to == S::Failed || to == S::Stopping;
        case S::Active: return to == S::Stopping || to == S::Failed;
        case S::Stopping: return to == S::Stopped || to == S::Failed;
        case S::Stopped:
        case S::Failed: return to == S::Starting || to == S::Disabled;
    }
    return false;
}

}  // namespace st::forwarding
