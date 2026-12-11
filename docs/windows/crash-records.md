# Crash records (Phase 12)

`platform/windows/CrashHandler` (Win32, no Qt) is installed by `main.cpp` as soon as the log folder is known.

## What happens on a crash

An unhandled SEH exception (access violation, stack overflow, illegal instruction, ...), an unhandled C++ exception,
`std::terminate`, a pure virtual call, an invalid parameter to a C runtime function, or `abort()` (also from `qFatal`)
writes two files into the log folder (Help > About shows it) and ends the process without the Windows error dialog:

| File | Contents |
|---|---|
| `crash-<UTC yyyyMMdd-HHmmss>-<pid>.dmp` | Minidump (`MiniDumpNormal` + unloaded modules): thread stacks and the module list, no heap |
| `crash-<UTC yyyyMMdd-HHmmss>-<pid>.txt` | Version, commit, time, process and thread id, kind, exception code, faulting module + offset (base name only), the dump's name |

Nothing is sent anywhere. The text record is formatted only from the fields above: no terminal content, no file
contents, no secrets, no folders (they can contain the user name). The minidump holds thread stacks, which can contain
fragments of whatever the program was processing; it should be looked at before it is shared.

Robustness: everything the handler needs (folder, version, `MiniDumpWriteDump` from System32's `dbghelp.dll`, two
events and a helper thread) is prepared at start. The crashing thread only hands its exception information to the helper
thread and waits at most 60 s; the helper writes both files (its stack is healthy even after a stack overflow, and the
main thread has a 64 KiB stack guarantee). A crash during the handling waits for the first record.

Phase 13: the text record also says whether the crashing thread was the main (user-interface) thread or a worker.
Every thread started after the handler is installed gets a 16 KiB stack guarantee from a TLS callback
(`DLL_THREAD_ATTACH`); before that, a stack overflow on a worker thread had no stack left for the handler and the
process ended without a record (found by `test_crash_handler::threadAndStackCrashes(worker-stack-overflow)`). The main
thread keeps its 64 KiB. Two threads crashing at once give one record (the second waits for the first).

## The next start

If the newest record is newer than the one last reported (`settings.ini`, `diagnostics/lastCrashRecord`), the
application logs it and shows a non-modal notice with the folder, the file name, what the files contain and an
**Open Folder** button. It is reported once.

Only the newest 10 record pairs are kept: at start, `pruneCrashRecords` deletes older ones (a `.txt` with its `.dmp`).
Only files named exactly `crash-<8 digits>-<6 digits>-<digits>.txt|.dmp` are touched.

## Testing

`securet --diagnostics --crash-test <kind>` (`access-violation`, `exception`, `abort`, `purecall`; Phase 13:
`worker-access-violation`, `stack-overflow`, `worker-stack-overflow`, `two-threads`) crashes on purpose
200 ms after start. Without `--diagnostics` the switch is ignored and logged. `test_crash_handler` runs the real
executable for each kind with a marker text on a loopback terminal, checks both files, that the text record contains
neither the marker nor the home folder nor the user name, that the next start reports the record once, and that the
switch needs `--diagnostics`. Measured (Debug): each crash ends the process within 0.5-1.4 s; minidumps 136-149 KB; the
marker was found in none of the four minidumps.
