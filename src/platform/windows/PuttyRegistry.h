#pragma once

#include <map>
#include <string>
#include <vector>

namespace st::platform::win {

struct RegistrySession {
    std::string key;                             // the subkey's name as it is (PuTTY escapes it)
    std::map<std::string, std::string> values;   // UTF-8; numbers in decimal
};

/// Reads the subkeys of `path` below `root` (an HKEY; nullptr: HKEY_CURRENT_USER), opened for reading only. Only the
/// values named in `names` are asked for: a value that is not in the list is never read, whatever it is called.
/// At most 5000 subkeys; texts longer than 4096 characters are left out. An empty result when the key does not exist.
[[nodiscard]] std::vector<RegistrySession> readRegistrySessions(void* root, const std::wstring& path, const std::vector<std::string>& names);

inline constexpr const wchar_t* kPuttySessionsKey = L"Software\\SimonTatham\\PuTTY\\Sessions";

}  // namespace st::platform::win
