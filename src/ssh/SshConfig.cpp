#include "ssh/SshConfig.h"

#include <algorithm>
#include <cctype>

namespace st::ssh {

namespace {

bool hasControl(const std::string& s) {
    return std::any_of(s.begin(), s.end(), [](unsigned char c) { return c < 0x20 || c == 0x7f; });
}

bool isAlnum(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; }

bool isIpv6Literal(const std::string& host) {
    std::string addr = host;
    if (const auto zone = addr.find('%'); zone != std::string::npos) {
        const std::string z = addr.substr(zone + 1);
        if (z.empty() || !std::all_of(z.begin(), z.end(), [](char c) { return isAlnum(c) || c == '_' || c == '.' || c == '-'; })) {
            return false;
        }
        addr.resize(zone);
    }
    if (addr.find(':') == std::string::npos || addr.size() < 2) {
        return false;
    }
    return std::all_of(addr.begin(), addr.end(), [](char c) { return std::isxdigit(static_cast<unsigned char>(c)) || c == ':' || c == '.'; });
}

}  // namespace

std::string_view toString(AuthMethodKind kind) noexcept {
    switch (kind) {
        case AuthMethodKind::Password: return "password";
        case AuthMethodKind::PublicKey: return "publickey";
        case AuthMethodKind::KeyboardInteractive: return "keyboard-interactive";
        case AuthMethodKind::Agent: return "agent";
    }
    return "?";
}

bool isValidHostName(const std::string& host) {
    if (host.empty() || host.size() > 253) {
        return false;
    }
    if (host.find(':') != std::string::npos) {
        return isIpv6Literal(host);
    }
    if (host.front() == '-' || host.front() == '.' || host.back() == '.' ) {
        return false;
    }
    return std::all_of(host.begin(), host.end(), [](char c) { return isAlnum(c) || c == '.' || c == '-' || c == '_'; }) &&
           host.find("..") == std::string::npos;
}

bool isValidUserName(const std::string& user) {
    return !user.empty() && user.size() <= 255 && user.front() != '-' && !hasControl(user);
}

bool isValidTerminalType(const std::string& term) {
    return !term.empty() && term.size() <= 64 &&
           std::all_of(term.begin(), term.end(), [](char c) { return isAlnum(c) || c == '.' || c == '_' || c == '+' || c == '-'; });
}

std::optional<std::string> validate(const SshSessionConfig& c) {
    if (!isValidHostName(c.host)) {
        return "Invalid host name";
    }
    if (c.port == 0) {
        return "Invalid port (1-65535)";
    }
    if (!isValidUserName(c.username)) {
        return "Invalid or missing user name";
    }
    if (c.authMethods.empty()) {
        return "No authentication method configured";
    }
    for (const auto& m : c.authMethods) {
        if (m.kind == AuthMethodKind::PublicKey && (m.privateKeyPath.empty() || hasControl(m.privateKeyPath))) {
            return "Public key authentication needs a valid private key file path";
        }
    }
    if (!isValidTerminalType(c.terminalType)) {
        return "Invalid terminal type";
    }
    if (c.columns == 0 || c.rows == 0) {
        return "Invalid terminal size";
    }
    if (c.keepalive.enabled && (c.keepalive.interval.count() < 1 || c.keepalive.countMax < 1)) {
        return "Invalid keepalive settings";
    }
    if (c.jumpChain.size() > kMaxJumpHops) {
        return "Too many jump hosts";
    }
    for (const JumpHop& hop : c.jumpChain) {
        if (!isValidHostName(hop.host) || hop.port == 0) {
            return "Invalid jump host address";
        }
        if (!isValidUserName(hop.username)) {
            return "Invalid or missing jump host user name";
        }
        for (const auto& m : hop.authMethods) {
            if (m.kind == AuthMethodKind::PublicKey && (m.privateKeyPath.empty() || hasControl(m.privateKeyPath))) {
                return "Jump host public key authentication needs a valid private key file path";
            }
        }
    }
    if (c.agentSource.kind == agent::AgentKind::Pipe && !agent::isValidAgentPipePath(c.agentSource.pipePath)) {
        return "The agent pipe must be a local named pipe path";
    }
    if (hasControl(c.startupCommand) || hasControl(c.agentSocketPath) || hasControl(c.recordOutputPath)) {
        return "Configuration contains control characters";
    }
    return std::nullopt;
}

namespace {
std::optional<std::string> parseProxyJumpImpl(const std::string& value, std::vector<JumpHop>& out, const std::string& defaultUser) {
    out.clear();
    std::string v = value;
    const auto trim = [](std::string s) {
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
        while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
        return s;
    };
    v = trim(v);
    if (v.empty() || v == "none") {
        return std::nullopt;
    }
    std::size_t start = 0;
    while (start <= v.size()) {
        std::size_t comma = start;
        bool inBracket = false;
        while (comma < v.size() && (v[comma] != ',' || inBracket)) {
            inBracket = v[comma] == '[' ? true : (v[comma] == ']' ? false : inBracket);
            ++comma;
        }
        std::string item = trim(v.substr(start, comma - start));
        start = comma + 1;
        if (item.empty()) {
            return "Empty jump host in ProxyJump";
        }
        JumpHop hop;
        hop.username = defaultUser;
        if (item.rfind("ssh://", 0) == 0) {
            item.erase(0, 6);
            if (!item.empty() && item.back() == '/') item.pop_back();
        }
        if (const auto at = item.rfind('@'); at != std::string::npos) {
            hop.username = item.substr(0, at);
            item.erase(0, at + 1);
        }
        if (!item.empty() && item.front() == '[') {
            const auto close = item.find(']');
            if (close == std::string::npos) {
                return "Unterminated '[' in ProxyJump host";
            }
            hop.host = item.substr(1, close - 1);
            std::string rest = item.substr(close + 1);
            if (!rest.empty()) {
                if (rest.front() != ':') return "Unexpected text after IPv6 address in ProxyJump";
                item = rest.substr(1);
            } else {
                item.clear();
            }
        } else {
            const auto colon = item.rfind(':');
            if (colon != std::string::npos && item.find(':') == colon) {
                hop.host = item.substr(0, colon);
                item = item.substr(colon + 1);
            } else {
                hop.host = item;  // a bare IPv6 literal or a plain name
                item.clear();
            }
        }
        if (!item.empty()) {
            unsigned long port = 0;
            for (char c : item) {
                if (c < '0' || c > '9') return "Invalid port in ProxyJump: " + item;
                port = port * 10 + static_cast<unsigned long>(c - '0');
                if (port > 65535) return "Invalid port in ProxyJump: " + item;
            }
            if (port == 0) return "Invalid port in ProxyJump: 0";
            hop.port = static_cast<std::uint16_t>(port);
        }
        if (!isValidHostName(hop.host)) {
            return "Invalid jump host name: " + hop.host;
        }
        if (!hop.username.empty() && !isValidUserName(hop.username)) {
            return "Invalid jump host user name";
        }
        out.push_back(std::move(hop));
        if (out.size() > kMaxJumpHops) {
            out.clear();
            return "Too many jump hosts (maximum " + std::to_string(kMaxJumpHops) + ")";
        }
        if (comma >= v.size()) {
            break;
        }
    }
    return std::nullopt;
}

}  // namespace

std::optional<std::string> parseProxyJump(const std::string& value, std::vector<JumpHop>& out, const std::string& defaultUser) {
    auto error = parseProxyJumpImpl(value, out, defaultUser);
    if (error) {
        out.clear();  // never hand back a partial chain
    }
    return error;
}

std::string toProxyJump(const std::vector<JumpHop>& hops) {
    std::string out;
    for (const JumpHop& h : hops) {
        if (!out.empty()) out += ',';
        if (!h.username.empty()) out += h.username + "@";
        out += h.host.find(':') != std::string::npos ? "[" + h.host + "]" : h.host;
        if (h.port != 22) out += ":" + std::to_string(h.port);
    }
    return out;
}
std::string displayName(const SshSessionConfig& c) {
    std::string out = c.username.empty() ? "" : c.username + "@";
    const bool v6 = c.host.find(':') != std::string::npos;
    if (c.port != 22) {
        out += v6 ? "[" + c.host + "]" : c.host;
        out += ":" + std::to_string(c.port);
    } else {
        out += c.host;
    }
    return out;
}

}  // namespace st::ssh
