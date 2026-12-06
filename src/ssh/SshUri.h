#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <variant>

namespace st::ssh {

struct SshUri {
    std::string host;  // IPv6 without brackets
    std::uint16_t port = 22;
    std::optional<std::string> username;
};

struct SshUriError {
    std::string message;
};

// Parses ssh://[user@]host[:port][/]. Rejects embedded passwords (user:pass@),
// paths, queries, fragments (no way to smuggle commands), invalid ports and invalid
// host names. IPv6 literals must be bracketed: ssh://user@[::1]:2222.
[[nodiscard]] std::variant<SshUri, SshUriError> parseSshUri(const std::string& text);

}  // namespace st::ssh
