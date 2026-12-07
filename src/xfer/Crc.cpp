#include "xfer/Crc.h"

#include <array>

namespace st::xfer {

namespace {

constexpr std::array<std::uint16_t, 256> makeCrc16Table() {
    std::array<std::uint16_t, 256> t{};
    for (std::uint32_t i = 0; i < 256; ++i) {
        std::uint16_t c = static_cast<std::uint16_t>(i << 8);
        for (int k = 0; k < 8; ++k) c = static_cast<std::uint16_t>((c & 0x8000) ? (c << 1) ^ 0x1021 : (c << 1));
        t[i] = c;
    }
    return t;
}

constexpr std::array<std::uint32_t, 256> makeCrc32Table() {
    std::array<std::uint32_t, 256> t{};
    for (std::uint32_t i = 0; i < 256; ++i) {
        std::uint32_t c = i;
        for (int k = 0; k < 8; ++k) c = (c & 1) ? (c >> 1) ^ 0xEDB88320u : (c >> 1);
        t[i] = c;
    }
    return t;
}

constexpr auto kCrc16 = makeCrc16Table();
constexpr auto kCrc32 = makeCrc32Table();

}  // namespace

std::uint16_t crc16Byte(std::uint8_t byte, std::uint16_t crc) noexcept {
    return static_cast<std::uint16_t>((crc << 8) ^ kCrc16[((crc >> 8) ^ byte) & 0xFF]);
}

std::uint16_t crc16(std::string_view data, std::uint16_t crc) noexcept {
    for (const char c : data) crc = crc16Byte(static_cast<std::uint8_t>(c), crc);
    return crc;
}

std::uint32_t crc32Byte(std::uint8_t byte, std::uint32_t reg) noexcept { return kCrc32[(reg ^ byte) & 0xFF] ^ (reg >> 8); }

std::uint32_t crc32Update(std::string_view data, std::uint32_t reg) noexcept {
    for (const char c : data) reg = crc32Byte(static_cast<std::uint8_t>(c), reg);
    return reg;
}

std::uint8_t checksum8(std::string_view data) noexcept {
    std::uint8_t sum = 0;
    for (const char c : data) sum = static_cast<std::uint8_t>(sum + static_cast<std::uint8_t>(c));
    return sum;
}

}  // namespace st::xfer
