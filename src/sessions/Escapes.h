#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace st::sessions {

/// Text with the escapes a user can type for what has no key in a text field (docs/sessions/macros.md, "Escapes"): \r Enter, \n line
/// feed, \t Tab, \b Backspace, \e Escape, \\ a backslash, \xHH one byte, \uHHHH one character. Anything else after a backslash is
/// an error, so a mistake is seen and not sent. Standard C++ only, fuzzed: key maps and imports bring such text from outside.
struct UnescapeResult {
    std::optional<std::string> bytes;
    std::string error;       // what is wrong, for the user
    std::size_t position = 0;  // where, in bytes
};
[[nodiscard]] UnescapeResult unescape(std::string_view text);

/// The other way round: `bytes` as text that unescape() turns back into the same bytes.
[[nodiscard]] std::string escape(std::string_view bytes);

}  // namespace st::sessions
