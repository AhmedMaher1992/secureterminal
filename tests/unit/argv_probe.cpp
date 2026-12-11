// Test helper for test_editor_launcher (Phase 12): writes the arguments it received, as Windows' own parser splits
// them (CommandLineToArgvW), one per line in UTF-8, to "<first argument>.args", then exits. No Qt.
#include <windows.h>
#include <shellapi.h>

#include <string>

int wmain() {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv == nullptr || argc < 2) return 2;
    std::wstring out;
    out += std::to_wstring(argc - 1) + L"\n";
    for (int i = 1; i < argc; ++i) out += std::wstring(argv[i]) + L"\n";
    const std::wstring target = std::wstring(argv[1]) + L".args";
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, out.c_str(), static_cast<int>(out.size()), nullptr, 0, nullptr, nullptr);
    std::string utf8(static_cast<std::size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, out.c_str(), static_cast<int>(out.size()), utf8.data(), bytes, nullptr, nullptr);
    HANDLE f = CreateFileW(target.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return 3;
    DWORD written = 0;
    WriteFile(f, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
    CloseHandle(f);
    LocalFree(argv);
    return 0;
}
