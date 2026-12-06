#pragma once

#include <functional>
#include <string>

namespace st::shell {

enum class WorkingDirectoryMode { Home, Configured, Inherit };

struct ResolvedDirectory {
    std::wstring path;     // empty: inherit the application's current directory
    std::wstring warning;  // non-empty when a requested directory was replaced
    bool ok = true;
    std::wstring error;
};

// Picks the directory a shell starts in, validating each candidate.
//  - Home:       the user's profile directory.
//  - Configured: `configured`; if it is not an existing directory the shell
//                falls back to the home directory and a warning describes why.
//  - Inherit:    the application's current directory (path left empty).
// If a needed fallback is also invalid the result is a failure with a message.
[[nodiscard]] ResolvedDirectory resolveWorkingDirectory(WorkingDirectoryMode mode, const std::wstring& configured,
                                                        const std::wstring& home,
                                                        const std::function<bool(const std::wstring&)>& isDirectory);

}  // namespace st::shell
