#include "shell/ShellDiscovery.h"

#include <algorithm>
#include <cwctype>

#ifdef _WIN32
#include <windows.h>
#endif

namespace st::shell {

namespace {

std::wstring lower(std::wstring s) {
    for (wchar_t& c : s) {
        c = static_cast<wchar_t>(std::towlower(c));
    }
    return s;
}

std::wstring join(const std::wstring& dir, const std::wstring& leaf) {
    if (dir.empty()) {
        return leaf;
    }
    return (dir.back() == L'\\' || dir.back() == L'/') ? dir + leaf : dir + L"\\" + leaf;
}

std::wstring fileName(const std::wstring& path) {
    const std::size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

bool exists(const DiscoveryEnvironment& env, const std::wstring& path) {
    return !path.empty() && env.fileExists && env.fileExists(path);
}

std::wstring call(const std::function<std::wstring(const std::wstring&)>& f, const std::wstring& arg) {
    return f ? f(arg) : std::wstring();
}

std::wstring findPwsh(const DiscoveryEnvironment& env) {
    if (const std::wstring found = call(env.searchPath, L"pwsh.exe"); exists(env, found)) {
        return found;
    }
    if (const std::wstring reg = call(env.registryAppPath, L"pwsh.exe"); exists(env, reg)) {
        return reg;
    }
    // Default install location of the MSI/MSIX-less package: <ProgramFiles>\PowerShell\<major>\pwsh.exe
    for (const wchar_t* var : {L"ProgramW6432", L"ProgramFiles"}) {
        const std::wstring root = call(env.getEnv, var);
        if (root.empty() || !env.subdirectories) {
            continue;
        }
        std::vector<std::wstring> versions = env.subdirectories(join(root, L"PowerShell"));
        // Highest stable major version first; previews ("7-preview") are not offered.
        versions.erase(std::remove_if(versions.begin(), versions.end(),
                                      [](const std::wstring& v) { return v.find(L"preview") != std::wstring::npos; }),
                       versions.end());
        std::sort(versions.begin(), versions.end(), [](const std::wstring& a, const std::wstring& b) {
            return std::wcstol(a.c_str(), nullptr, 10) > std::wcstol(b.c_str(), nullptr, 10);
        });
        for (const std::wstring& v : versions) {
            const std::wstring candidate = join(join(join(root, L"PowerShell"), v), L"pwsh.exe");
            if (exists(env, candidate)) {
                return candidate;
            }
        }
    }
    // Microsoft Store installs are exposed through an execution alias.
    const std::wstring local = call(env.getEnv, L"LOCALAPPDATA");
    if (!local.empty()) {
        const std::wstring alias = join(join(join(local, L"Microsoft"), L"WindowsApps"), L"pwsh.exe");
        if (exists(env, alias)) {
            return alias;
        }
    }
    return {};
}

}  // namespace

std::vector<ShellInfo> discoverShells(const DiscoveryEnvironment& env) {
    std::vector<ShellInfo> shells;
    const auto add = [&](std::wstring name, std::wstring path, ShellType type, std::vector<std::wstring> args) {
        if (path.empty()) {
            return;
        }
        const std::wstring key = lower(path);
        if (std::any_of(shells.begin(), shells.end(), [&](const ShellInfo& s) { return lower(s.executablePath) == key; })) {
            return;
        }
        shells.push_back(ShellInfo{std::move(name), std::move(path), type, std::move(args)});
    };

    if (const std::wstring pwsh = findPwsh(env); !pwsh.empty()) {
        add(L"PowerShell", pwsh, ShellType::PowerShell, {L"-NoLogo"});
    }

    const std::wstring sys = env.systemDirectory ? env.systemDirectory() : std::wstring();
    if (!sys.empty()) {
        const std::wstring ps = join(join(join(sys, L"WindowsPowerShell"), L"v1.0"), L"powershell.exe");
        if (exists(env, ps)) {
            add(L"Windows PowerShell", ps, ShellType::WindowsPowerShell, {L"-NoLogo"});
        }
    }

    std::wstring cmd = call(env.getEnv, L"ComSpec");
    if (!exists(env, cmd)) {
        cmd = sys.empty() ? std::wstring() : join(sys, L"cmd.exe");
        if (!exists(env, cmd)) {
            cmd.clear();
        }
    }
    add(L"Command Prompt", cmd, ShellType::Cmd, {});
    return shells;
}

std::optional<ShellInfo> preferredShell(const std::vector<ShellInfo>& shells) {
    for (const ShellType type : {ShellType::PowerShell, ShellType::WindowsPowerShell, ShellType::Cmd}) {
        for (const ShellInfo& s : shells) {
            if (s.type == type) {
                return s;
            }
        }
    }
    if (!shells.empty()) {
        return shells.front();
    }
    return std::nullopt;
}

std::optional<ShellInfo> shellFromPath(const std::wstring& path, const DiscoveryEnvironment& env) {
    if (!exists(env, path)) {
        return std::nullopt;
    }
    const std::wstring name = lower(fileName(path));
    ShellInfo info;
    info.executablePath = path;
    info.displayName = fileName(path);
    info.type = ShellType::Custom;
    if (name == L"cmd.exe") {
        info.type = ShellType::Cmd;
    } else if (name == L"powershell.exe") {
        info.type = ShellType::WindowsPowerShell;
        info.defaultArguments = {L"-NoLogo"};
    } else if (name == L"pwsh.exe") {
        info.type = ShellType::PowerShell;
        info.defaultArguments = {L"-NoLogo"};
    }
    return info;
}

#ifdef _WIN32
DiscoveryEnvironment systemDiscoveryEnvironment() {
    DiscoveryEnvironment env;
    env.fileExists = [](const std::wstring& p) {
        const DWORD a = ::GetFileAttributesW(p.c_str());
        return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
    };
    env.getEnv = [](const std::wstring& name) {
        const DWORD n = ::GetEnvironmentVariableW(name.c_str(), nullptr, 0);
        if (n == 0) {
            return std::wstring();
        }
        std::wstring v(n, L'\0');
        const DWORD got = ::GetEnvironmentVariableW(name.c_str(), v.data(), n);
        v.resize(got);
        return v;
    };
    env.systemDirectory = [] {
        wchar_t buf[MAX_PATH];
        const UINT n = ::GetSystemDirectoryW(buf, MAX_PATH);
        return n > 0 && n < MAX_PATH ? std::wstring(buf, n) : std::wstring();
    };
    env.searchPath = [](const std::wstring& exe) {
        wchar_t buf[MAX_PATH * 2];
        const DWORD n = ::SearchPathW(nullptr, exe.c_str(), nullptr, static_cast<DWORD>(std::size(buf)), buf, nullptr);
        return n > 0 && n < std::size(buf) ? std::wstring(buf, n) : std::wstring();
    };
    env.registryAppPath = [](const std::wstring& exe) {
        const std::wstring key = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\" + exe;
        wchar_t buf[MAX_PATH * 2];
        DWORD size = sizeof(buf) - sizeof(wchar_t);
        if (::RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), nullptr, RRF_RT_REG_SZ, nullptr, buf, &size) != ERROR_SUCCESS) {
            return std::wstring();
        }
        return std::wstring(buf);
    };
    env.subdirectories = [](const std::wstring& dir) {
        std::vector<std::wstring> names;
        WIN32_FIND_DATAW fd;
        HANDLE h = ::FindFirstFileW((dir + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) {
            return names;
        }
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 && fd.cFileName[0] != L'.') {
                names.emplace_back(fd.cFileName);
            }
        } while (::FindNextFileW(h, &fd));
        ::FindClose(h);
        return names;
    };
    return env;
}
#endif

}  // namespace st::shell
