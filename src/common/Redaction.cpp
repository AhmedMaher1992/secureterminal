#include "common/Redaction.h"

#include <regex>

namespace st::log {

namespace {

constexpr std::string_view kMask = "***REDACTED***";

const std::regex& keyValuePattern() {
    static const std::regex re(
        R"((pass(?:word|wd|phrase)?|pwd|secret|token|api[_-]?key)(\s*[=:]\s*)("[^"]*"|'[^']*'|\S+))",
        std::regex::icase | std::regex::optimize);
    return re;
}

std::size_t findNoCase(std::string_view hay, std::string_view needle, std::size_t from) {
    for (std::size_t i = from; i + needle.size() <= hay.size(); ++i) {
        std::size_t j = 0;
        while (j < needle.size() && (hay[i + j] | 0x20) == (needle[j] | 0x20)) {
            ++j;
        }
        if (j == needle.size()) {
            return i;
        }
    }
    return std::string_view::npos;
}

// Replaces every "-----BEGIN ... PRIVATE KEY-----" block (up to its END
// marker, or to the end of input when truncated) with the mask.
std::string maskPemBlocks(std::string_view text) {
    constexpr std::string_view begin = "-----BEGIN ";
    constexpr std::string_view keyTag = "PRIVATE KEY-----";
    constexpr std::string_view end = "-----END ";
    std::string out;
    std::size_t pos = 0;
    while (pos < text.size()) {
        const std::size_t b = findNoCase(text, begin, pos);
        if (b == std::string_view::npos) {
            break;
        }
        const std::size_t tag = findNoCase(text, keyTag, b + begin.size());
        const std::size_t headerEnd = text.find("-----", b + begin.size());
        if (tag == std::string_view::npos || headerEnd == std::string_view::npos ||
            tag + keyTag.size() - 5 != headerEnd) {
            out.append(text.substr(pos, b + begin.size() - pos));
            pos = b + begin.size();
            continue;
        }
        out.append(text.substr(pos, b - pos));
        out.append(kMask);
        const std::size_t e = findNoCase(text, end, tag + keyTag.size());
        if (e == std::string_view::npos) {
            return out;
        }
        const std::size_t eKey = findNoCase(text, keyTag, e + end.size());
        pos = eKey == std::string_view::npos ? text.size() : eKey + keyTag.size();
    }
    out.append(text.substr(pos));
    return out;
}

bool mayContainSecret(std::string_view text) {
    auto contains = [&](std::string_view needle) {
        for (std::size_t i = 0; i + needle.size() <= text.size(); ++i) {
            std::size_t j = 0;
            while (j < needle.size() &&
                   (text[i + j] | 0x20) == (needle[j] | 0x20)) {
                ++j;
            }
            if (j == needle.size()) {
                return true;
            }
        }
        return false;
    };
    return contains("pass") || contains("pwd") || contains("secret") ||
           contains("token") || contains("key");
}

}  // namespace

std::string redact(std::string_view text) {
    if (!mayContainSecret(text)) {
        return std::string(text);
    }
    const std::string masked = maskPemBlocks(text);
    return std::regex_replace(masked, keyValuePattern(), "$1$2" + std::string(kMask));
}

}  // namespace st::log
