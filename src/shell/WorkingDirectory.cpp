#include "shell/WorkingDirectory.h"

namespace st::shell {

ResolvedDirectory resolveWorkingDirectory(WorkingDirectoryMode mode, const std::wstring& configured, const std::wstring& home,
                                          const std::function<bool(const std::wstring&)>& isDirectory) {
    ResolvedDirectory r;
    if (mode == WorkingDirectoryMode::Inherit) {
        return r;
    }
    if (mode == WorkingDirectoryMode::Configured) {
        if (configured.empty()) {
            r.warning = L"No working directory was configured; starting in the home directory.";
        } else if (isDirectory(configured)) {
            r.path = configured;
            return r;
        } else {
            r.warning = L"The working directory '" + configured + L"' does not exist or is not a directory; starting in the home directory.";
        }
    }
    if (!home.empty() && isDirectory(home)) {
        r.path = home;
        return r;
    }
    if (mode == WorkingDirectoryMode::Configured) {
        // Neither the configured nor the home directory is usable: inherit instead of failing the session.
        r.warning += L" The home directory is also unavailable; using the application's current directory.";
        return r;
    }
    r.warning = L"The home directory '" + home + L"' is unavailable; using the application's current directory.";
    return r;
}

}  // namespace st::shell
