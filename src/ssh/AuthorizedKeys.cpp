#include "ssh/AuthorizedKeys.h"

#include <array>
#include <vector>

#include "security/Sha1.h"

namespace st::ssh {

namespace {

constexpr std::array<std::string_view, 9> kKeyTypes = {
    "ssh-ed25519",
    "ssh-rsa",
    "ecdsa-sha2-nistp256",
    "ecdsa-sha2-nistp384",
    "ecdsa-sha2-nistp521",
    "sk-ssh-ed25519@openssh.com",
    "sk-ecdsa-sha2-nistp256@openssh.com",
    "ssh-dss",
    "ssh-ed448",
};

bool knownType(std::string_view type) {
    for (const auto t : kKeyTypes) {
        if (t == type) return true;
    }
    return false;
}

bool isSpace(char c) { return c == ' ' || c == '\t'; }

/// Printable ASCII and UTF-8 bytes are fine in a comment; C0 controls and DEL are not.
bool isControl(char c) {
    const auto u = static_cast<unsigned char>(c);
    return u < 0x20 || u == 0x7f;
}

/// The SSH wire blob starts with a uint32 length and the key type name.
bool blobStartsWithType(std::string_view blob, std::string_view type) {
    if (blob.size() < 4) return false;
    const std::size_t len = (static_cast<std::size_t>(static_cast<unsigned char>(blob[0])) << 24) |
                            (static_cast<std::size_t>(static_cast<unsigned char>(blob[1])) << 16) |
                            (static_cast<std::size_t>(static_cast<unsigned char>(blob[2])) << 8) |
                            static_cast<std::size_t>(static_cast<unsigned char>(blob[3]));
    return len == type.size() && blob.size() >= 4 + len && blob.substr(4, len) == type;
}

/// Splits an authorized_keys line into whitespace-separated tokens; a double-quoted part (an option value such as
/// command="a b") stays inside its token. A backslash escapes the next character inside quotes, as sshd reads it.
std::vector<std::string_view> tokens(std::string_view line) {
    std::vector<std::string_view> out;
    std::size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && isSpace(line[i])) ++i;
        if (i >= line.size()) break;
        const std::size_t start = i;
        bool quoted = false;
        while (i < line.size() && (quoted || !isSpace(line[i]))) {
            if (line[i] == '\\' && quoted && i + 1 < line.size()) {
                i += 2;
                continue;
            }
            if (line[i] == '"') quoted = !quoted;
            ++i;
        }
        out.push_back(line.substr(start, i - start));
    }
    return out;
}

}  // namespace

std::string PublicKeyLine::text() const {
    std::string out = type + ' ' + base64;
    if (!comment.empty()) {
        out += ' ';
        out += comment;
    }
    return out;
}

std::optional<PublicKeyLine> parsePublicKeyLine(std::string_view text) {
    if (text.size() > kMaxPublicKeyLine) return std::nullopt;
    if (text.ends_with("\r\n")) {
        text.remove_suffix(2);
    } else if (text.ends_with('\n')) {
        text.remove_suffix(1);
    }
    while (!text.empty() && isSpace(text.front())) text.remove_prefix(1);
    while (!text.empty() && isSpace(text.back())) text.remove_suffix(1);
    for (const char c : text) {
        if (isControl(c) && c != '\t') return std::nullopt;  // a second line, NUL, escape sequences ...
    }
    const std::size_t typeEnd = text.find_first_of(" \t");
    if (typeEnd == std::string_view::npos) return std::nullopt;
    PublicKeyLine key;
    key.type = std::string(text.substr(0, typeEnd));
    if (!knownType(key.type)) return std::nullopt;
    std::string_view rest = text.substr(typeEnd);
    while (!rest.empty() && isSpace(rest.front())) rest.remove_prefix(1);
    const std::size_t blobEnd = rest.find_first_of(" \t");
    const std::string_view blob64 = rest.substr(0, blobEnd);
    if (blob64.empty()) return std::nullopt;
    const auto blob = st::security::base64Decode(blob64);
    if (!blob || !blobStartsWithType(*blob, key.type)) return std::nullopt;
    key.base64 = std::string(blob64);
    if (blobEnd != std::string_view::npos) {
        std::string_view comment = rest.substr(blobEnd);
        while (!comment.empty() && isSpace(comment.front())) comment.remove_prefix(1);
        std::string c(comment);
        for (char& ch : c) {
            if (ch == '\t') ch = ' ';
        }
        key.comment = std::move(c);
    }
    return key;
}

AuthorizedKeysPlan planAuthorizedKeysAppend(std::string_view existing, const PublicKeyLine& key) {
    AuthorizedKeysPlan plan;
    std::size_t pos = 0;
    while (pos < existing.size()) {
        std::size_t end = existing.find('\n', pos);
        if (end == std::string_view::npos) end = existing.size();
        std::string_view line = existing.substr(pos, end - pos);
        pos = end + 1;
        if (line.ends_with('\r')) line.remove_suffix(1);
        std::size_t first = 0;
        while (first < line.size() && isSpace(line[first])) ++first;
        if (first >= line.size() || line[first] == '#') continue;
        const auto parts = tokens(line);
        for (std::size_t i = 0; i + 1 < parts.size(); ++i) {
            if (parts[i] == key.type && parts[i + 1] == key.base64) {
                plan.alreadyPresent = true;
                return plan;
            }
        }
    }
    if (!existing.empty() && existing.back() != '\n') plan.append = "\n";
    plan.append += key.text();
    plan.append += '\n';
    return plan;
}

}  // namespace st::ssh
