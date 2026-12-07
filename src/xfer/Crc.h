#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace st::xfer {

/// CRC-16/XMODEM (polynomial 0x1021, initial value 0, no reflection): XMODEM-CRC, YMODEM and ZMODEM 16-bit frames.
[[nodiscard]] std::uint16_t crc16(std::string_view data, std::uint16_t crc = 0) noexcept;
[[nodiscard]] std::uint16_t crc16Byte(std::uint8_t byte, std::uint16_t crc) noexcept;

/// CRC-32 (IEEE 802.3, reflected 0xEDB88320). `crc32Update` works on the inverted register (start at 0xFFFFFFFF and
/// invert at the end, as ZMODEM frames do); `crc32` returns the finished value.
[[nodiscard]] std::uint32_t crc32Update(std::string_view data, std::uint32_t reg) noexcept;
[[nodiscard]] std::uint32_t crc32Byte(std::uint8_t byte, std::uint32_t reg) noexcept;
[[nodiscard]] inline std::uint32_t crc32(std::string_view data) noexcept { return ~crc32Update(data, 0xFFFFFFFFu); }

/// The 8-bit arithmetic checksum of original XMODEM.
[[nodiscard]] std::uint8_t checksum8(std::string_view data) noexcept;

}  // namespace st::xfer
