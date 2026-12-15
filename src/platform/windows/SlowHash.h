#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace st::platform::win {

/// PBKDF2-HMAC-SHA-512 by Windows' own cryptography (BCrypt), 64 bytes. Empty when Windows refuses. Takes as long as the
/// rounds make it: never call it on the GUI thread.
[[nodiscard]] std::vector<std::uint8_t> pbkdf2Sha512(std::string_view password, const std::vector<std::uint8_t>& salt, std::uint64_t rounds);

/// Bytes from Windows' random number generator; empty when it fails (then nothing may be protected with them).
[[nodiscard]] std::vector<std::uint8_t> randomBytes(std::size_t count);

}  // namespace st::platform::win
