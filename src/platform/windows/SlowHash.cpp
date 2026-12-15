#include "platform/windows/SlowHash.h"

#include <windows.h>
#include <bcrypt.h>

namespace st::platform::win {

std::vector<std::uint8_t> pbkdf2Sha512(std::string_view password, const std::vector<std::uint8_t>& salt, std::uint64_t rounds) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA512_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG))) return {};
    std::vector<std::uint8_t> out(64);
    const NTSTATUS status = BCryptDeriveKeyPBKDF2(algorithm, reinterpret_cast<PUCHAR>(const_cast<char*>(password.data())), static_cast<ULONG>(password.size()),
                                                  const_cast<PUCHAR>(salt.data()), static_cast<ULONG>(salt.size()), rounds, out.data(),
                                                  static_cast<ULONG>(out.size()), 0);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (!BCRYPT_SUCCESS(status)) return {};
    return out;
}

std::vector<std::uint8_t> randomBytes(std::size_t count) {
    std::vector<std::uint8_t> out(count);
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, out.data(), static_cast<ULONG>(out.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG))) return {};
    return out;
}

}  // namespace st::platform::win
