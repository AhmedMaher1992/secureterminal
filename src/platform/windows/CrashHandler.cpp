#include "platform/windows/CrashHandler.h"

// clang-format off
#include <windows.h>
#include <dbghelp.h>
// clang-format on

#include <algorithm>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <exception>
#include <iterator>
#include <stdexcept>

namespace st::platform::win {

namespace {

using MiniDumpWriteDumpFn = BOOL(WINAPI*)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION,
                                          PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);

// Application-defined codes for crashes that are not SEH exceptions (bit 29 set: customer code).
constexpr DWORD kCodeTerminate = 0xE5540001;
constexpr DWORD kCodePureCall = 0xE5540002;
constexpr DWORD kCodeInvalidParameter = 0xE5540003;
constexpr DWORD kCodeAbort = 0xE5540004;
constexpr DWORD kCodeCpp = 0xE06D7363;  // MSVC C++ exception

// Everything the handler needs, prepared at install time: no allocation after a crash.
struct State {
    wchar_t directory[1024] = {};
    char version[64] = {};
    char commit[64] = {};
    MiniDumpWriteDumpFn writeDump = nullptr;
    HANDLE request = nullptr;  // auto-reset: a crash is to be recorded
    HANDLE done = nullptr;     // manual-reset: the record is written
    HANDLE thread = nullptr;
    // Filled by the crashing thread before `request` is set.
    EXCEPTION_POINTERS* pointers = nullptr;
    DWORD threadId = 0;
    DWORD mainThreadId = 0;  // the thread that installed the handler (the GUI thread)
    const char* kind = "";
    volatile LONG entered = 0;
    bool installed = false;
    bool result = false;
};
State g;

const char* describeCode(DWORD code) {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION: return "access violation";
        case EXCEPTION_STACK_OVERFLOW: return "stack overflow";
        case EXCEPTION_ILLEGAL_INSTRUCTION: return "illegal instruction";
        case EXCEPTION_INT_DIVIDE_BY_ZERO: return "integer division by zero";
        case EXCEPTION_IN_PAGE_ERROR: return "in-page error";
        case EXCEPTION_PRIV_INSTRUCTION: return "privileged instruction";
        case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "array bounds exceeded";
        case EXCEPTION_DATATYPE_MISALIGNMENT: return "datatype misalignment";
        case 0xC0000409: return "stack buffer overrun / fail fast";
        case kCodeCpp: return "unhandled C++ exception";
        case kCodeTerminate: return "std::terminate (unhandled C++ exception)";
        case kCodePureCall: return "pure virtual function call";
        case kCodeInvalidParameter: return "invalid parameter passed to a C runtime function";
        case kCodeAbort: return "abort()";
        default: return "unhandled exception";
    }
}

// Writes a narrow string to a file handle.
void put(HANDLE file, const char* text) {
    DWORD written = 0;
    WriteFile(file, text, static_cast<DWORD>(std::strlen(text)), &written, nullptr);
}

// "module.dll+0x1234" for an address (base name only, no folders: they can contain the user name).
void moduleOffset(const void* address, char* out, size_t size) {
    HMODULE module = nullptr;
    if (address == nullptr ||
        !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            static_cast<LPCWSTR>(address), &module)) {
        std::snprintf(out, size, "%p (no module)", address);
        return;
    }
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(module, path, MAX_PATH);
    const wchar_t* base = std::wcsrchr(path, L'\\');
    base = base != nullptr ? base + 1 : path;
    char name[MAX_PATH] = {};
    WideCharToMultiByte(CP_UTF8, 0, base, -1, name, static_cast<int>(sizeof name), nullptr, nullptr);
    std::snprintf(out, size, "%s+0x%llx", name,
                  static_cast<unsigned long long>(reinterpret_cast<const char*>(address) - reinterpret_cast<const char*>(module)));
}

// Runs on the helper thread: writes the minidump and the text record of the crash described in g.
void writeRecord() {
    SYSTEMTIME t{};
    GetSystemTime(&t);
    const DWORD pid = GetCurrentProcessId();
    wchar_t dumpPath[1200] = {};
    wchar_t textPath[1200] = {};
    wchar_t dumpName[128] = {};
    std::swprintf(dumpName, 128, L"crash-%04u%02u%02u-%02u%02u%02u-%lu", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond,
                  static_cast<unsigned long>(pid));
    std::swprintf(dumpPath, 1200, L"%ls\\%ls.dmp", g.directory, dumpName);
    std::swprintf(textPath, 1200, L"%ls\\%ls.txt", g.directory, dumpName);

    bool dumpWritten = false;
    HANDLE dump = CreateFileW(dumpPath, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (dump != INVALID_HANDLE_VALUE && g.writeDump != nullptr) {
        MINIDUMP_EXCEPTION_INFORMATION info{};
        info.ThreadId = g.threadId;
        info.ExceptionPointers = g.pointers;
        info.ClientPointers = FALSE;
        dumpWritten = g.writeDump(GetCurrentProcess(), pid, dump, static_cast<MINIDUMP_TYPE>(MiniDumpNormal | MiniDumpWithUnloadedModules),
                                  g.pointers != nullptr ? &info : nullptr, nullptr, nullptr) != FALSE;
    }
    if (dump != INVALID_HANDLE_VALUE) CloseHandle(dump);

    HANDLE text = CreateFileW(textPath, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (text == INVALID_HANDLE_VALUE) return;
    char line[512];
    const DWORD code = g.pointers != nullptr && g.pointers->ExceptionRecord != nullptr ? g.pointers->ExceptionRecord->ExceptionCode : 0;
    const void* address = g.pointers != nullptr && g.pointers->ExceptionRecord != nullptr ? g.pointers->ExceptionRecord->ExceptionAddress : nullptr;
    char where[MAX_PATH + 64] = {};
    moduleOffset(address, where, sizeof where);
    char name[128] = {};
    WideCharToMultiByte(CP_UTF8, 0, dumpName, -1, name, static_cast<int>(sizeof name), nullptr, nullptr);
    put(text, "SecureTerminal crash record\r\n");
    std::snprintf(line, sizeof line, "version: %s\r\ncommit: %s\r\n", g.version, g.commit);
    put(text, line);
    std::snprintf(line, sizeof line, "time (UTC): %04u-%02u-%02u %02u:%02u:%02u\r\nprocess id: %lu\r\nthread id: %lu\r\n", t.wYear, t.wMonth,
                  t.wDay, t.wHour, t.wMinute, t.wSecond, static_cast<unsigned long>(pid), static_cast<unsigned long>(g.threadId));
    put(text, line);
    put(text, g.threadId == g.mainThreadId ? "thread: main (user interface)\r\n" : "thread: worker\r\n");
    std::snprintf(line, sizeof line, "kind: %s\r\nexception code: 0x%08lX (%s)\r\naddress: %s\r\n", g.kind, static_cast<unsigned long>(code),
                  describeCode(code), where);
    put(text, line);
    if (code == EXCEPTION_ACCESS_VIOLATION && g.pointers->ExceptionRecord->NumberParameters >= 2) {
        const ULONG_PTR op = g.pointers->ExceptionRecord->ExceptionInformation[0];
        std::snprintf(line, sizeof line, "access: %s at 0x%llx\r\n", op == 0 ? "read" : (op == 1 ? "write" : "execute"),
                      static_cast<unsigned long long>(g.pointers->ExceptionRecord->ExceptionInformation[1]));
        put(text, line);
    }
    std::snprintf(line, sizeof line, "minidump: %s.dmp (%s)\r\n", name, dumpWritten ? "written" : "could not be written");
    put(text, line);
    put(text, "This record was written on this computer only; nothing was sent. It contains no terminal content and no\r\n"
              "secrets. The minidump holds thread stacks, which can contain fragments of what the program was processing.\r\n");
    CloseHandle(text);
}

DWORD WINAPI helperThread(LPVOID) {
    for (;;) {
        if (WaitForSingleObject(g.request, INFINITE) != WAIT_OBJECT_0) return 0;
        writeRecord();
        SetEvent(g.done);
    }
}

// Hands the crash to the helper thread and waits until it is recorded. A second crash while recording waits too.
void handOver(EXCEPTION_POINTERS* pointers, const char* kind) {
    if (InterlockedExchange(&g.entered, 1) != 0) {
        WaitForSingleObject(g.done, 60000);
        return;
    }
    g.pointers = pointers;
    g.threadId = GetCurrentThreadId();
    g.kind = kind;
    SetEvent(g.request);
    WaitForSingleObject(g.done, 60000);
}

LONG WINAPI unhandledFilter(EXCEPTION_POINTERS* pointers) {
    const DWORD code = pointers != nullptr && pointers->ExceptionRecord != nullptr ? pointers->ExceptionRecord->ExceptionCode : 0;
    handOver(pointers, describeCode(code));
    return EXCEPTION_EXECUTE_HANDLER;  // ends the process without the Windows error dialog
}

int recordFilter(EXCEPTION_POINTERS* pointers, const char* kind) {
    handOver(pointers, kind);
    return EXCEPTION_EXECUTE_HANDLER;
}

// For crashes that are not SEH exceptions: raise one to get a context for the dump, then end the process.
[[noreturn]] void recordAndExit(DWORD code, const char* kind) {
    __try {
        RaiseException(code, EXCEPTION_NONCONTINUABLE, 0, nullptr);
    } __except (recordFilter(GetExceptionInformation(), kind)) {
    }
    TerminateProcess(GetCurrentProcess(), code);
    for (;;) Sleep(INFINITE);
}

void onTerminate() { recordAndExit(kCodeTerminate, "std::terminate (unhandled C++ exception)"); }
void onPureCall() { recordAndExit(kCodePureCall, "pure virtual function call"); }
void onInvalidParameter(const wchar_t*, const wchar_t*, const wchar_t*, unsigned int, uintptr_t) {
    recordAndExit(kCodeInvalidParameter, "invalid parameter passed to a C runtime function");
}
void onAbort(int) { recordAndExit(kCodeAbort, "abort()"); }

// Phase 13: a thread whose stack overflows has almost no stack left for the handler; without a guarantee the
// exception dispatch overflows again and Windows ends the process with no record (measured: a worker-thread stack
// overflow left nothing). The main thread gets 64 KiB at install; every thread started afterwards gets 16 KiB through
// this TLS callback, which Windows runs on each new thread (DLL_THREAD_ATTACH) before its start routine.
constexpr ULONG kWorkerGuarantee = 16 * 1024;
volatile LONG g_guaranteeThreads = 0;  // set once the handler is installed

void NTAPI threadStarted(PVOID, DWORD reason, PVOID) {
    if (reason == DLL_THREAD_ATTACH && g_guaranteeThreads != 0) {
        ULONG guarantee = kWorkerGuarantee;
        SetThreadStackGuarantee(&guarantee);
    }
}

}  // namespace

// The TLS callback table entry (the linker includes `_tls_used` and the symbol below, so neither is discarded).
#pragma comment(linker, "/INCLUDE:_tls_used")
#pragma comment(linker, "/INCLUDE:st_crash_tls_callback")
#pragma section(".CRT$XLB", long, read)
extern "C" __declspec(allocate(".CRT$XLB")) const PIMAGE_TLS_CALLBACK st_crash_tls_callback = &threadStarted;

bool installCrashHandler(const CrashHandlerConfig& config) {
    if (g.installed) return g.result;
    g.installed = true;
    if (config.directory.empty() || config.directory.size() >= std::size(g.directory)) return false;
    wcsncpy_s(g.directory, config.directory.c_str(), _TRUNCATE);
    strncpy_s(g.version, config.version.c_str(), _TRUNCATE);
    strncpy_s(g.commit, config.commit.c_str(), _TRUNCATE);
    // dbghelp.dll from System32 only (the process restricts DLL search to it as well).
    HMODULE dbghelp = LoadLibraryExW(L"dbghelp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (dbghelp == nullptr) return false;
    g.writeDump = reinterpret_cast<MiniDumpWriteDumpFn>(reinterpret_cast<void*>(GetProcAddress(dbghelp, "MiniDumpWriteDump")));
    g.request = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g.done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (g.writeDump == nullptr || g.request == nullptr || g.done == nullptr) return false;
    g.mainThreadId = GetCurrentThreadId();
    g.thread = CreateThread(nullptr, 256 * 1024, &helperThread, nullptr, 0, nullptr);
    if (g.thread == nullptr) return false;
    ULONG guarantee = 64 * 1024;  // room for the handler after a stack overflow on this (the main) thread
    SetThreadStackGuarantee(&guarantee);
    InterlockedExchange(&g_guaranteeThreads, 1);  // threads started from now on (see threadStarted)
    SetUnhandledExceptionFilter(&unhandledFilter);
    std::set_terminate(&onTerminate);
    _set_purecall_handler(&onPureCall);
    _set_invalid_parameter_handler(&onInvalidParameter);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);  // no message box, no Windows error report
    std::signal(SIGABRT, &onAbort);
    g.result = true;
    return true;
}

namespace {

struct PureBase;
__declspec(noinline) void callPure(PureBase* p);
struct PureBase {
    PureBase() { callPure(this); }  // during construction the object is a PureBase: its pure function is called
    virtual ~PureBase() = default;
    virtual void pure() = 0;
};
__declspec(noinline) void callPure(PureBase* p) { p->pure(); }
struct PureDerived : PureBase {
    void pure() override {}
};

[[noreturn]] void throwUncaught() { throw std::runtime_error("diagnostics: unhandled exception"); }

#pragma warning(push)
#pragma warning(disable : 4717)  // recursive on all control paths: that is the point
__declspec(noinline) int recurse(volatile char* previous) {
    volatile char frame[4096];
    frame[0] = previous != nullptr ? previous[0] : 1;
    return recurse(frame) + frame[0];
}
#pragma warning(pop)

void nullWrite() {
    volatile int* p = nullptr;
    *p = 1;
}

/// Runs `fn` on a new thread (1 MiB stack) and never returns.
[[noreturn]] void onWorker(LPTHREAD_START_ROUTINE fn, int threads) {
    for (int i = 0; i < threads; ++i) CloseHandle(CreateThread(nullptr, 1024 * 1024, fn, nullptr, 0, nullptr));
    for (;;) Sleep(INFINITE);
}

HANDLE g_go = nullptr;  // TwoThreads: released together
DWORD WINAPI workerNullWrite(LPVOID) {
    if (g_go != nullptr) WaitForSingleObject(g_go, INFINITE);
    nullWrite();
    return 0;
}
DWORD WINAPI workerRecurse(LPVOID) { return static_cast<DWORD>(recurse(nullptr)); }

}  // namespace

void crashForTesting(CrashKind kind) {
    switch (kind) {
        case CrashKind::AccessViolation: {
            volatile int* p = nullptr;
            *p = 1;
            break;
        }
        case CrashKind::CppException: throwUncaught();
        case CrashKind::Abort: std::abort();
        case CrashKind::PureCall: {
            PureDerived d;
            (void)d;
            break;
        }
        case CrashKind::WorkerAccessViolation: onWorker(&workerNullWrite, 1);
        case CrashKind::StackOverflow: (void)recurse(nullptr); break;
        case CrashKind::WorkerStackOverflow: onWorker(&workerRecurse, 1);
        case CrashKind::TwoThreads: {
            g_go = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            CloseHandle(CreateThread(nullptr, 1024 * 1024, &workerNullWrite, nullptr, 0, nullptr));
            CloseHandle(CreateThread(nullptr, 1024 * 1024, &workerNullWrite, nullptr, 0, nullptr));
            Sleep(100);  // both are waiting
            SetEvent(g_go);
            for (;;) Sleep(INFINITE);
        }
    }
    std::abort();
}

namespace {
/// crash-<8 digits>-<6 digits>-<digits>.<ext>: the stem if `name` is a record file with extension `ext`.
bool isRecordName(const std::wstring& name, const wchar_t* ext, std::wstring* stem) {
    const std::wstring dotExt = std::wstring(L".") + ext;
    if (name.size() <= 6 + 8 + 1 + 6 + 1 + dotExt.size() || name.compare(0, 6, L"crash-") != 0) return false;
    if (_wcsicmp(name.c_str() + name.size() - dotExt.size(), dotExt.c_str()) != 0) return false;
    const std::wstring s = name.substr(0, name.size() - dotExt.size());
    for (std::size_t i = 6; i < 14; ++i) if (!iswdigit(s[i])) return false;
    if (s[14] != L'-') return false;
    for (std::size_t i = 15; i < 21; ++i) if (!iswdigit(s[i])) return false;
    if (s[21] != L'-' || s.size() < 23) return false;
    for (std::size_t i = 22; i < s.size(); ++i) if (!iswdigit(s[i])) return false;
    if (stem != nullptr) *stem = s;
    return true;
}
}  // namespace

int pruneCrashRecords(const std::wstring& directory, std::size_t keep) {
    std::vector<std::wstring> stems;
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW((directory + L"\\crash-*").c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) return 0;
    do {
        if ((data.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0) continue;
        std::wstring stem;
        if (isRecordName(data.cFileName, L"txt", &stem) || isRecordName(data.cFileName, L"dmp", &stem)) stems.push_back(stem);
    } while (FindNextFileW(find, &data));
    FindClose(find);
    std::sort(stems.begin(), stems.end());
    stems.erase(std::unique(stems.begin(), stems.end()), stems.end());
    int deleted = 0;
    for (std::size_t i = 0; i + keep < stems.size(); ++i) {
        for (const wchar_t* ext : {L".txt", L".dmp"}) {
            if (DeleteFileW((directory + L"\\" + stems[i] + ext).c_str())) ++deleted;
        }
    }
    return deleted;
}

std::vector<std::wstring> crashRecords(const std::wstring& directory) {
    std::vector<std::wstring> out;
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileW((directory + L"\\crash-*.txt").c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) return out;
    do {
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) out.emplace_back(data.cFileName);
    } while (FindNextFileW(find, &data));
    FindClose(find);
    std::sort(out.begin(), out.end());
    return out;
}

}  // namespace st::platform::win
