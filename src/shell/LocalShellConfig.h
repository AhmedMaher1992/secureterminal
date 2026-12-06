#pragma once

#include <optional>
#include <string>
#include <vector>

#include "shell/EnvironmentBlock.h"
#include "shell/ShellDiscovery.h"
#include "shell/WorkingDirectory.h"

namespace st::shell {

// Everything needed to start a local shell session. Plain data (no Qt, no
// Windows types), so it can later be stored in a session profile.
struct LocalShellConfig {
    ShellInfo shell;
    // Replaces the shell's default arguments when set. Always passed as a
    // structured list, never concatenated into a command string.
    std::optional<std::vector<std::wstring>> arguments;
    WorkingDirectoryMode workingDirectoryMode = WorkingDirectoryMode::Home;
    std::wstring workingDirectory;
    // Applied to the child's copy of the environment only.
    std::vector<EnvOverride> environment;
    bool advertiseTrueColor = true;  // sets COLORTERM=truecolor for the child
    // Passes the application's VT stream through conhost unmodified when the OS
    // supports it. Off by default: accepted on Windows 11 22631 but with no
    // observable effect (alternate-screen switches are still consumed by conhost).
    bool preferPassthrough = false;
    unsigned short columns = 80;
    unsigned short rows = 24;
};

}  // namespace st::shell
