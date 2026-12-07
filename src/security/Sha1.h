#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace st::security {

/// SHA-1 and HMAC-SHA1, only for matching OpenSSH's hashed known_hosts entries (`|1|salt|HMAC-SHA1(salt, host)`), which
/// is a lookup format, not a security boundary. Not to be used for anything that needs collision resistance.
using Sha1Digest = std::array<std::uint8_t, 20>;
[[nodiscard]] Sha1Digest sha1(std::string_view data);
[[nodiscard]] Sha1Digest hmacSha1(std::string_view key, std::string_view message);

/// Standard base64 (with padding); nullopt for malformed input.
[[nodiscard]] std::optional<std::string> base64Decode(std::string_view text);
[[nodiscard]] std::string base64Encode(std::string_view bytes);

}  // namespace st::security
