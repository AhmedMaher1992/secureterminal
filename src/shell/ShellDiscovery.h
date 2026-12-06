#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace st::shell {

enum class ShellType { Cmd, WindowsPowerShell, PowerShell, Custom };

struct ShellInfo {
    std::wstring displayName;
    std::wstring executablePath;
    ShellType type = ShellType::Custom;
    std::vector<std::wstring> defaultArguments;
};

// Everything discovery needs from the machine, injectable so tests can simulate
// systems with and without particular shells.
struct DiscoveryEnvironment {
    std::function<bool(const std::wstring& path)> fileExists;                    // existing regular file
    std::function<std::wstring(const std::wstring& name)> getEnv;                // "" when unset
    std::function<std::wstring()> systemDirectory;                               // e.g. C:\Windows\System32
    std::function<std::wstring(const std::wstring& exeName)> searchPath;         // first match on PATH, or ""
    std::function<std::wstring(const std::wstring& exeName)> registryAppPath;    // "App Paths" entry, or ""
    std::function<std::vector<std::wstring>(const std::wstring& dir)> subdirectories;  // names only
};

// Finds the installed shells, de-duplicated by path, in display order:
// PowerShell 7+, Windows PowerShell, Command Prompt. A shell that is not
// installed is simply absent.
[[nodiscard]] std::vector<ShellInfo> discoverShells(const DiscoveryEnvironment& env);

// The shell to open by default: PowerShell 7 if installed, else Windows PowerShell, else cmd.
[[nodiscard]] std::optional<ShellInfo> preferredShell(const std::vector<ShellInfo>& shells);

// Describes an arbitrary executable chosen by the user (type inferred from its file name).
[[nodiscard]] std::optional<ShellInfo> shellFromPath(const std::wstring& path, const DiscoveryEnvironment& env);

#ifdef _WIN32
// Discovery against the real machine.
[[nodiscard]] DiscoveryEnvironment systemDiscoveryEnvironment();
#endif

}  // namespace st::shell
