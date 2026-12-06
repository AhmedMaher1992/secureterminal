#include "shell/CommandLine.h"

namespace st::shell {

std::wstring quoteArgument(std::wstring_view arg, bool forceQuotes) {
    if (!forceQuotes && !arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring_view::npos) {
        return std::wstring(arg);
    }
    std::wstring out;
    out.reserve(arg.size() + 2);
    out.push_back(L'"');
    for (auto it = arg.begin();; ++it) {
        std::size_t backslashes = 0;
        while (it != arg.end() && *it == L'\\') {
            ++it;
            ++backslashes;
        }
        if (it == arg.end()) {
            // Backslashes before the closing quote must be doubled.
            out.append(backslashes * 2, L'\\');
            break;
        }
        if (*it == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
        } else {
            out.append(backslashes, L'\\');
            out.push_back(*it);
        }
    }
    out.push_back(L'"');
    return out;
}

CommandLineResult buildCommandLine(std::wstring_view executable, const std::vector<std::wstring>& arguments) {
    CommandLineResult r;
    if (executable.empty()) {
        r.error = "executable path is empty";
        return r;
    }
    for (const wchar_t c : executable) {
        if (c == L'"' || c < 0x20) {
            r.error = "executable path contains a quote or control character";
            return r;
        }
    }
    for (const std::wstring& a : arguments) {
        if (a.find(L'\0') != std::wstring::npos) {
            r.error = "argument contains a NUL character";
            return r;
        }
    }
    // argv[0] is parsed without escape processing, so a plain quoted path is correct.
    r.commandLine = L"\"" + std::wstring(executable) + L"\"";
    for (const std::wstring& a : arguments) {
        r.commandLine.push_back(L' ');
        r.commandLine += quoteArgument(a);
    }
    r.ok = true;
    return r;
}

}  // namespace st::shell
