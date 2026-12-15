#include "ssh/SshUri.h"

#include <algorithm>
#include <cctype>

#include "ssh/SshConfig.h"

namespace st::ssh {

namespace {

SshUriError fail(std::string m) { return SshUriError{std::move(m)}; }

int hexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Decodes %XX in the user name; returns nullopt on malformed escapes.
std::optional<std::string> percentDecode(const std::string& s) {
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '%') {
            out += s[i];
            continue;
        }
        if (s.size() - i < 3) {
            return std::nullopt;
        }
        const int hi = hexValue(s[i + 1]);
        const int lo = hexValue(s[i + 2]);
        if (hi < 0 || lo < 0) {
            return std::nullopt;
        }
        out += static_cast<char>(hi * 16 + lo);
        i += 2;
    }
    return out;
}

}  // namespace

std::variant<SshUri, SshUriError> parseSshUri(const std::string& text) {
    constexpr std::string_view scheme = "ssh://";
    if (text.size() < scheme.size() ||
        !std::equal(scheme.begin(), scheme.end(), text.begin(),
                    [](char a, char b) { return a == std::tolower(static_cast<unsigned char>(b)); })) {
        return fail("Not an ssh:// URI");
    }
    std::string rest = text.substr(scheme.size());
    if (std::any_of(rest.begin(), rest.end(), [](unsigned char c) { return c <= 0x20 || c == 0x7f; })) {
        return fail("URI contains whitespace or control characters");
    }
    if (!rest.empty() && rest.back() == '/') {
        rest.pop_back();
    }
    if (rest.find_first_of("/?#\\") != std::string::npos) {
        return fail("Paths, queries and fragments are not accepted in SSH URIs");
    }

    SshUri uri;
    if (const auto at = rest.rfind('@'); at != std::string::npos) {
        const std::string userinfo = rest.substr(0, at);
        rest = rest.substr(at + 1);
        if (userinfo.find(':') != std::string::npos) {
            return fail("Passwords in SSH URIs are not accepted");
        }
        auto user = percentDecode(userinfo);
        if (!user || !isValidUserName(*user)) {
            return fail("Invalid user name");
        }
        uri.username = std::move(*user);
    }

    std::string hostPart = rest;
    std::string portPart;
    if (!rest.empty() && rest.front() == '[') {
        const auto close = rest.find(']');
        if (close == std::string::npos) {
            return fail("Unterminated IPv6 literal");
        }
        hostPart = rest.substr(1, close - 1);
        const std::string after = rest.substr(close + 1);
        if (!after.empty()) {
            if (after.front() != ':') {
                return fail("Unexpected characters after IPv6 literal");
            }
            portPart = after.substr(1);
            if (portPart.empty()) {
                return fail("Empty port");
            }
        }
        if (hostPart.find(':') == std::string::npos) {
            return fail("Brackets are only valid around IPv6 literals");
        }
    } else if (const auto colon = rest.find(':'); colon != std::string::npos) {
        if (rest.find(':', colon + 1) != std::string::npos) {
            return fail("IPv6 addresses must be enclosed in brackets");
        }
        hostPart = rest.substr(0, colon);
        portPart = rest.substr(colon + 1);
        if (portPart.empty()) {
            return fail("Empty port");
        }
    }
    if (!isValidHostName(hostPart)) {
        return fail("Invalid host name");
    }
    uri.host = hostPart;
    if (!portPart.empty()) {
        if (portPart.size() > 5 || !std::all_of(portPart.begin(), portPart.end(), [](unsigned char c) { return std::isdigit(c); })) {
            return fail("Invalid port");
        }
        const int port = std::stoi(portPart);
        if (port < 1 || port > 65535) {
            return fail("Port out of range (1-65535)");
        }
        uri.port = static_cast<std::uint16_t>(port);
    }
    return uri;
}

std::variant<SshUri, SshUriError> parseConnectTarget(const std::string& text) {
    const auto first = text.find_first_not_of(" \t");
    if (first == std::string::npos) {
        return fail("Enter a session name, a host or user@host:port");
    }
    const std::string t = text.substr(first, text.find_last_not_of(" \t") - first + 1);
    if (t.size() > 1024) {
        return fail("The address is too long");
    }
    if (t.find_first_of(" \t") != std::string::npos) {
        return fail("Not a host: an address contains no blanks, and commands are not accepted here");
    }
    const auto scheme = t.find("://");
    if (scheme == std::string::npos) {
        return parseSshUri("ssh://" + t);
    }
    auto parsed = parseSshUri(t);
    if (const auto* e = std::get_if<SshUriError>(&parsed); e != nullptr && e->message == "Not an ssh:// URI") {
        return fail("Only ssh:// addresses can be opened here");
    }
    return parsed;
}

}  // namespace st::ssh
