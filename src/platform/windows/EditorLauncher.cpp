#include "platform/windows/EditorLauncher.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shlwapi.h>

#include <vector>

namespace st::platform::win {

std::optional<std::wstring> defaultTextEditor() {
    DWORD size = 0;
    if (AssocQueryStringW(ASSOCF_INIT_IGNOREUNKNOWN, ASSOCSTR_EXECUTABLE, L".txt", L"open", nullptr, &size) == S_FALSE && size > 1) {
        std::wstring exe(size, L'\0');
        if (SUCCEEDED(AssocQueryStringW(ASSOCF_INIT_IGNOREUNKNOWN, ASSOCSTR_EXECUTABLE, L".txt", L"open", exe.data(), &size))) {
            exe.resize(wcslen(exe.c_str()));
            const DWORD attributes = GetFileAttributesW(exe.c_str());
            // Store apps report a package path that cannot be started with CreateProcessW; fall back to Notepad then.
            if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 && exe.size() > 4 &&
                _wcsicmp(exe.c_str() + exe.size() - 4, L".exe") == 0) {
                return exe;
            }
        }
    }
    wchar_t windows[MAX_PATH];
    const UINT n = GetSystemWindowsDirectoryW(windows, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return std::nullopt;
    std::wstring notepad = std::wstring(windows) + L"\\notepad.exe";
    if (GetFileAttributesW(notepad.c_str()) == INVALID_FILE_ATTRIBUTES) {
        notepad = std::wstring(windows) + L"\\System32\\notepad.exe";
        if (GetFileAttributesW(notepad.c_str()) == INVALID_FILE_ATTRIBUTES) return std::nullopt;
    }
    return notepad;
}

std::optional<std::wstring> editorCommandLine(const std::wstring& program, const std::wstring& file) {
    for (const std::wstring* s : {&program, &file}) {
        if (s->empty()) return std::nullopt;
        for (const wchar_t c : *s) {
            if (c == L'"' || c < 0x20) return std::nullopt;  // cannot be quoted as one argument
        }
    }
    // A trailing backslash would escape the closing quote for the program's argument parser.
    if (file.back() == L'\\') return std::nullopt;
    return L"\"" + program + L"\" \"" + file + L"\"";
}

bool isLaunchableProgram(const std::wstring& program) {
    // Fully qualified: "C:\..." or "\\server\share\..." (a bare name, "dir\x.exe", "\x.exe" or "C:x.exe" would be
    // resolved against the current folder or drive).
    const bool drive = program.size() > 3 && ((program[0] >= L'A' && program[0] <= L'Z') || (program[0] >= L'a' && program[0] <= L'z')) &&
                       program[1] == L':' && program[2] == L'\\';
    const bool unc = program.size() > 2 && program[0] == L'\\' && program[1] == L'\\';
    if (!drive && !unc) return false;
    // Only a program file: CreateProcessW starts a .bat or .cmd through cmd.exe, which would parse the file name.
    if (program.size() < 5 || _wcsicmp(program.c_str() + program.size() - 4, L".exe") != 0) return false;
    for (const wchar_t c : program) {
        if (c < 0x20 || c == L'"' || c == L'*' || c == L'?' || c == L'<' || c == L'>' || c == L'|') return false;
    }
    const DWORD attributes = GetFileAttributesW(program.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

LaunchResult launchEditor(const std::wstring& program, const std::wstring& file) {
    LaunchResult r;
    // Phase 13: checked here, not only in Options: settings.ini can be edited by hand.
    if (!isLaunchableProgram(program)) {
        r.error = makeWinError("the editor must be an existing program file (.exe) given with its full path", ERROR_BAD_EXE_FORMAT);
        return r;
    }
    const auto line = editorCommandLine(program, file);
    if (!line) {
        r.error = makeWinError("the file path cannot be passed to the editor", ERROR_INVALID_NAME);
        return r;
    }
    std::vector<wchar_t> commandLine(line->begin(), line->end());
    commandLine.push_back(L'\0');
    std::wstring folder = file.substr(0, file.find_last_of(L'\\'));
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(program.c_str(), commandLine.data(), nullptr, nullptr, FALSE, 0, nullptr,
                        folder.empty() ? nullptr : folder.c_str(), &si, &pi)) {
        r.error = makeWinErrorFromLastError("starting the editor");
        return r;
    }
    r.processId = pi.dwProcessId;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return r;
}

}  // namespace st::platform::win
