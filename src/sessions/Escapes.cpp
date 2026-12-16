#include "sessions/Escapes.h"

namespace st::sessions {

namespace {

int hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// The value of exactly `digits` hexadecimal digits at `at`, or -1.
int number(std::string_view text, std::size_t at, int digits) {
    if (at + static_cast<std::size_t>(digits) > text.size()) return -1;
    int value = 0;
    for (int i = 0; i < digits; ++i) {
        const int d = hex(text[at + static_cast<std::size_t>(i)]);
        if (d < 0) return -1;
        value = value * 16 + d;
    }
    return value;
}

void appendUtf8(std::string& out, int cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

// The length of a valid UTF-8 character of more than one byte at `at`, or 0.
std::size_t wideAt(std::string_view s, std::size_t at) {
    const auto b = [&](std::size_t i) { return at + i < s.size() ? static_cast<unsigned char>(s[at + i]) : 0u; };
    const auto more = [&](std::size_t i) { return (b(i) & 0xC0u) == 0x80u; };
    const unsigned first = b(0);
    if (first >= 0xC2 && first <= 0xDF && more(1)) return 2;
    if (first >= 0xE0 && first <= 0xEF && more(1) && more(2)) {
        if ((first == 0xE0 && b(1) < 0xA0) || (first == 0xED && b(1) >= 0xA0)) return 0;
        return 3;
    }
    if (first >= 0xF0 && first <= 0xF4 && more(1) && more(2) && more(3)) {
        if ((first == 0xF0 && b(1) < 0x90) || (first == 0xF4 && b(1) >= 0x90)) return 0;
        return 4;
    }
    return 0;
}

}  // namespace

UnescapeResult unescape(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    const auto fail = [](std::size_t at, std::string why) { return UnescapeResult{std::nullopt, std::move(why), at}; };
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c != '\\') {
            if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) return fail(i, "a control character; write it as an escape, for example \\r");
            out.push_back(c);
            continue;
        }
        if (i + 1 >= text.size()) return fail(i, "a backslash at the end; write \\\\ for a backslash");
        switch (text[i + 1]) {
            case 'r': out.push_back('\r'); break;
            case 'n': out.push_back('\n'); break;
            case 't': out.push_back('\t'); break;
            case 'b': out.push_back('\b'); break;
            case 'e': out.push_back('\x1b'); break;
            case '\\': out.push_back('\\'); break;
            case 'x': {
                const int v = number(text, i + 2, 2);
                if (v < 0) return fail(i, "\\x needs two hexadecimal digits, for example \\x1b");
                out.push_back(static_cast<char>(v));
                i += 2;
                break;
            }
            case 'u': {
                const int v = number(text, i + 2, 4);
                if (v < 0) return fail(i, "\\u needs four hexadecimal digits, for example \\u00e4");
                if (v >= 0xD800 && v <= 0xDFFF) return fail(i, "\\u cannot name half of a character");
                appendUtf8(out, v);
                i += 4;
                break;
            }
            default: return fail(i, "unknown escape \\" + std::string(1, text[i + 1] >= 0x20 && text[i + 1] < 0x7f ? text[i + 1] : '?') + "; known are \\r \\n \\t \\b \\e \\\\ \\xHH \\uHHHH");
        }
        ++i;
    }
    return {std::move(out), {}, 0};
}

std::string escape(std::string_view bytes) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string out;
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        const auto c = static_cast<unsigned char>(bytes[i]);
        switch (c) {
            case '\r': out += "\\r"; continue;
            case '\n': out += "\\n"; continue;
            case '\t': out += "\\t"; continue;
            case '\b': out += "\\b"; continue;
            case 0x1b: out += "\\e"; continue;
            case '\\': out += "\\\\"; continue;
            default: break;
        }
        if (c >= 0x20 && c < 0x7f) {
            out.push_back(static_cast<char>(c));
        } else if (const std::size_t n = wideAt(bytes, i); n > 0) {
            out.append(bytes.substr(i, n));
            i += n - 1;
        } else {
            out += "\\x";
            out.push_back(digits[c >> 4]);
            out.push_back(digits[c & 0x0F]);
        }
    }
    return out;
}

}  // namespace st::sessions
