#include "xfer/FileHeader.h"

#include <algorithm>
#include <cstdio>

namespace st::xfer {

namespace {
// Parses an unsigned number in `base` at `pos`; advances past it. nullopt when there is no digit.
std::optional<std::uint64_t> number(std::string_view s, std::size_t& pos, int base) {
    while (pos < s.size() && s[pos] == ' ') ++pos;
    std::uint64_t v = 0;
    std::size_t start = pos;
    while (pos < s.size()) {
        const char c = s[pos];
        const int d = c >= '0' && c <= '9' ? c - '0' : -1;
        if (d < 0 || d >= base) break;
        if (v > (UINT64_MAX - static_cast<std::uint64_t>(d)) / static_cast<std::uint64_t>(base)) return std::nullopt;  // overflow
        v = v * static_cast<std::uint64_t>(base) + static_cast<std::uint64_t>(d);
        ++pos;
    }
    if (pos == start) return std::nullopt;
    return v;
}
}  // namespace

FileInfo parseFileHeader(std::string_view data) {
    FileInfo info;
    const auto nul = data.find('\0');
    info.name = std::string(data.substr(0, std::min<std::size_t>(nul == std::string_view::npos ? data.size() : nul, 1024)));
    if (nul == std::string_view::npos) return info;
    std::string_view rest = data.substr(nul + 1);
    rest = rest.substr(0, std::min(rest.find('\0'), rest.size()));
    std::size_t pos = 0;
    if (auto size = number(rest, pos, 10)) info.size = *size;
    else return info;
    if (auto mtime = number(rest, pos, 8); mtime && *mtime > 0 && *mtime < (1ull << 40)) info.modified = static_cast<std::int64_t>(*mtime);
    if (auto mode = number(rest, pos, 8); mode && *mode <= 07777777) info.mode = static_cast<std::uint32_t>(*mode);
    return info;
}

std::string makeFileHeader(const FileInfo& info, int filesLeft, std::uint64_t bytesLeft) {
    std::string h = info.name;
    h += '\0';
    char meta[128];
    std::snprintf(meta, sizeof meta, "%llu %llo %o 0 %d %llu", static_cast<unsigned long long>(info.size.value_or(0)),
                  static_cast<unsigned long long>(std::max<std::int64_t>(0, info.modified.value_or(0))), info.mode != 0 ? info.mode : 0100644u,
                  filesLeft, static_cast<unsigned long long>(bytesLeft));
    h += meta;
    h += '\0';
    return h;
}

}  // namespace st::xfer
