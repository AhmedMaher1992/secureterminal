#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace st::platform::win {

/// Local crash records (Phase 12). After installCrashHandler(), an unhandled SEH exception (access violation, stack
/// overflow, ...), an unhandled C++ exception (std::terminate), a pure virtual call, an invalid CRT parameter or abort()
/// writes two files into `directory` and ends the process:
///
///   crash-<UTC yyyyMMdd-HHmmss>-<pid>.dmp   a minidump (MiniDumpNormal: thread stacks and module list, no heap)
///   crash-<UTC yyyyMMdd-HHmmss>-<pid>.txt   a short text record: version, commit, time, kind, exception code,
///                                            faulting module and offset, thread id, the dump's file name
///
/// Nothing is sent anywhere. The text record holds no terminal content, no file contents and no secrets: it is
/// formatted only from the fields above (module base names, no paths). The minidump contains thread stacks, which can
/// hold fragments of whatever the program was processing (the user guide says so).
///
/// The work happens on a helper thread started at install time; the crashing thread only hands over its exception
/// information and waits (at most 60 s). All names and buffers are prepared at install time, so the handler does not
/// allocate. Windows only; Qt-free.
struct CrashHandlerConfig {
    std::wstring directory;  // where records are written (the log folder)
    std::string version;     // e.g. "1.0.0-rc2"
    std::string commit;
};

/// Installs the handlers (once; later calls return the first result). False when the helper thread or dbghelp.dll
/// (System32) is not available; the process then runs without crash records.
bool installCrashHandler(const CrashHandlerConfig& config);

/// What a test or the diagnostics switch can provoke (only with --diagnostics in the application).
/// Phase 13: an access violation on a worker thread, a stack overflow on the main or a worker thread, and two worker
/// threads crashing at the same moment.
enum class CrashKind { AccessViolation, CppException, Abort, PureCall, WorkerAccessViolation, StackOverflow, WorkerStackOverflow, TwoThreads };
[[noreturn]] void crashForTesting(CrashKind kind);

/// Crash records in `directory` (the .txt files, newest last by name).
[[nodiscard]] std::vector<std::wstring> crashRecords(const std::wstring& directory);

/// Phase 13: keeps the newest `keep` records (by name, which sorts by time) and deletes older ones, each with its
/// .dmp. Only files named exactly crash-<8 digits>-<6 digits>-<digits>.txt / .dmp are touched. Returns how many files
/// were deleted.
int pruneCrashRecords(const std::wstring& directory, std::size_t keep = 10);

}  // namespace st::platform::win
