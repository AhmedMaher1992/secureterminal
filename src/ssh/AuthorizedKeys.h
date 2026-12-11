#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace st::ssh {

/// One OpenSSH public key line, "type base64 [comment]" (the format of an id_*.pub file and of an authorized_keys
/// entry without options). Pure C++, no libssh: used to check what is uploaded and to plan the change to
/// ~/.ssh/authorized_keys before anything is written. See docs/ssh/keys.md.
struct PublicKeyLine {
    std::string type;     // "ssh-ed25519", "ssh-rsa", ...
    std::string base64;   // the key blob, standard base64
    std::string comment;  // may be empty; never contains control characters

    /// "type base64" plus " comment" when there is one. No line ending.
    [[nodiscard]] std::string text() const;
};

/// Longest accepted public key line (an RSA 16384-bit key is about 2.8 KB of base64).
inline constexpr std::size_t kMaxPublicKeyLine = 16 * 1024;
/// Largest authorized_keys file the upload reads and extends; anything larger is left alone and reported.
inline constexpr std::size_t kMaxAuthorizedKeysSize = 1024 * 1024;

/// Parses one public key line. Accepts leading/trailing spaces and one trailing line ending (CRLF or LF), nothing else:
/// no options, no second line, no control characters, a known key type, and a base64 blob that decodes and starts with
/// the same type name (so a pasted line with a wrong type or a truncated blob is refused). nullopt when malformed.
[[nodiscard]] std::optional<PublicKeyLine> parsePublicKeyLine(std::string_view text);

/// The change to make to an authorized_keys file whose current bytes are `existing`.
struct AuthorizedKeysPlan {
    bool alreadyPresent = false;  // some line already authorizes this key (with or without options or comment)
    std::string append;           // bytes to append at the end; empty when alreadyPresent
};

/// Never rewrites what is there: the plan only ever appends. A file that does not end with a line ending gets one
/// before the new line, so the last existing entry is kept intact. Matching is by key type and blob, anywhere on a line
/// (so "from=\"...\" ssh-ed25519 AAAA... old comment" counts as present); comment lines ("#...") never match.
[[nodiscard]] AuthorizedKeysPlan planAuthorizedKeysAppend(std::string_view existing, const PublicKeyLine& key);

}  // namespace st::ssh
