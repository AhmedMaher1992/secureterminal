#pragma once

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace st::shell {

using EnvVar = std::pair<std::wstring, std::wstring>;

// An override applied on top of the inherited environment. `value == nullopt` removes the variable.
struct EnvOverride {
    std::wstring name;
    std::optional<std::wstring> value;
};

struct EnvironmentResult {
    bool ok = false;
    std::vector<wchar_t> block;  // UTF-16, "NAME=value\0...\0\0", sorted case-insensitively
    std::string error;
};

// Splits a Win32 environment block (as returned by GetEnvironmentStringsW) into variables.
[[nodiscard]] std::vector<EnvVar> parseEnvironmentBlock(const wchar_t* block);

// Merges `overrides` into `base` (names are case-insensitive; an override keeps
// its own spelling) and serializes the result for CreateProcessW. The process's
// own environment is never modified. Rejects empty names, names containing '='
// or NUL, and values containing NUL.
[[nodiscard]] EnvironmentResult buildEnvironmentBlock(std::vector<EnvVar> base, const std::vector<EnvOverride>& overrides);

}  // namespace st::shell
