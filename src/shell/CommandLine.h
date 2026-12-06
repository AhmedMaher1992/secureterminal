#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace st::shell {

// Quotes one argument so that CommandLineToArgvW / the MSVC runtime parse it back
// to exactly `arg` (backslashes before quotes are doubled, embedded quotes are
// escaped). Arguments without spaces, tabs, newlines or quotes are left as-is
// unless `forceQuotes` is set.
[[nodiscard]] std::wstring quoteArgument(std::wstring_view arg, bool forceQuotes = false);

struct CommandLineResult {
    bool ok = false;
    std::wstring commandLine;
    std::string error;  // set when !ok
};

// Builds "\"<executable>\" arg1 arg2 ..." from structured parts. The command
// line is never assembled from a user-supplied string, so arguments cannot
// inject additional arguments or commands. Rejects an empty executable, an
// executable containing '"' or control characters, and NUL in any argument.
//
// Note: arguments follow the CommandLineToArgvW convention. cmd.exe applies its
// own metacharacter rules ( & | ^ < > ) to text after /c or /k, so callers that
// pass such text to cmd.exe are responsible for that layer of escaping.
[[nodiscard]] CommandLineResult buildCommandLine(std::wstring_view executable, const std::vector<std::wstring>& arguments);

}  // namespace st::shell
