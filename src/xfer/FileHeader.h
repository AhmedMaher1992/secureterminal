#pragma once

#include <string>
#include <string_view>

#include "xfer/Engine.h"

namespace st::xfer {

/// The file header of YMODEM block 0 and of the ZMODEM ZFILE subpacket:
///   name NUL size [mtime [mode [serial [filesleft [bytesleft]]]]] NUL
/// with size decimal and mtime/mode octal; everything after the name is optional. Never throws; garbage after the name
/// leaves the fields unset. The name is returned exactly as sent (bounded to 1024 bytes): the sink decides what to do
/// with it.
[[nodiscard]] FileInfo parseFileHeader(std::string_view data);
[[nodiscard]] std::string makeFileHeader(const FileInfo& info, int filesLeft = 0, std::uint64_t bytesLeft = 0);

}  // namespace st::xfer
