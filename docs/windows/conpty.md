# Windows ConPTY local shell transport (Phase 2)

## Architecture

```
 TerminalView (GUI thread)
      │ keys → TerminalInput (VT bytes)            paint ◄── dirty rows
      ▼                                                         ▲
 TerminalSession ── parse (time-sliced) ─► Terminal engine (parser/state/buffer)
      │  attachTransport / flow control (pause at 4 MB backlog, resume at 1 MB)
      ▼
 TerminalTransport  (interface: open/close/write/resize/state, dataReceived signal)
      ▼
 LocalShellTransport  (Qt, GUI thread: staging buffer, coalesced drain, resize coalescing)
      ▼  callbacks from the I/O thread
 ConPtySession  (src/platform/windows, no Qt)  ── 1 I/O thread per terminal (+ short-lived closer)
      ▼
 CreatePseudoConsole ── conhost ── cmd.exe / powershell.exe / pwsh.exe
```

The engine knows nothing about ConPTY; SSH/Telnet/serial transports will implement the same interface.
Files: `src/platform/windows/` (`WinHandle`, `WinError`, `ConPtyApi`, `ConPtySession`) and `src/shell/`
(`CommandLine`, `EnvironmentBlock`, `WorkingDirectory`, `ShellDiscovery`, `LocalShellConfig`, `LocalShellTransport`).

## Process creation

1. Two overlapped named pipes with unguessable names (`FIRST_PIPE_INSTANCE`, one instance, remote clients rejected).
   conhost gets the "theirs" ends; we keep the overlapped "ours" ends. All handles are non-inheritable.
2. `CreatePseudoConsole` (resolved from kernel32 at runtime; absent before Windows 10 1809 gives a clear error).
3. `STARTUPINFOEX` with `PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE`, plus `PROC_THREAD_ATTRIBUTE_JOB_LIST` so the
   child starts inside a kill-on-close job (no orphans, even if the app crashes). `CreateProcessW` is called with
   `bInheritHandles=FALSE`, `STARTF_USESTDHANDLES` with null handles (the child must not inherit our redirected
   stdio) and `CREATE_UNICODE_ENVIRONMENT`.
4. The executable is passed verbatim as `lpApplicationName`; the command line comes from `buildCommandLine`
   (CommandLineToArgvW-compatible quoting; rejects quotes/control chars in the executable and NUL in arguments).
   Arguments are always structured, never concatenated shell text.
5. Environment: inherited block plus per-session overrides (sorted, case-insensitive, validated); the global
   environment is never modified. Working directory: home / configured / inherit; an invalid configured directory
   falls back with a warning shown to the user.
6. `SetConsoleCtrlHandler(nullptr, FALSE)` immediately before `CreateProcessW` (Phase 8b). "Ignore Ctrl+C" lives in the
   process parameters (`ConsoleFlags` bit 0) and every child inherits it. Git Bash/MSYS starts native programs with it
   set (the same as `CREATE_NEW_PROCESS_GROUP`), so a test binary or `securet.exe` launched from Git Bash passed it to the
   shell on the pseudoconsole and from there to `ping`, `python` etc.: the CTRL_C_EVENT ConPTY raises for 0x03 was
   ignored. Measured: `ConsoleFlags=0x1` in processes started from this machine's Git Bash, and the cmd shell's own
   flag (read from its PEB) was 1 before the fix and 0 after. The call also clears the flag for our own process; the GUI
   has no console, and console hosts such as test binaries get Windows' default Ctrl+C behaviour.

## Threading model

* **GUI thread**: `LocalShellTransport`, `TerminalSession`, `TerminalView`. Never blocks on the pty.
* **I/O thread (one per terminal)**: setup (pipes, pseudoconsole, process), overlapped read/write on the pipes,
  exit detection, final drain, completion callback.
* **Closer thread (transient)**: runs `ClosePseudoConsole` while the I/O thread keeps draining output, so the
  documented close-time deadlock cannot occur. It is detached only if it hangs.
* Input: bounded queue (16 MB) written by the I/O thread. Output: delivered as raw bytes (no decoding; partial
  UTF-8/escape sequences are the engine's job). `LocalShellTransport` stages output under a mutex and posts at most
  one queued `drain()` per burst; above 1 MB staged it pauses reading, which backs up the pipe and throttles the
  child. `TerminalSession` additionally pauses the transport at a 4 MB parse backlog.
* `exited` is emitted only after all output has been delivered.

## Shutdown

`close()` asks the closer thread to call `ClosePseudoConsole`; if the process is still alive after 2 s the job is
terminated. `kill()` terminates the job at once; the destructor kills and joins. The app's `closeEvent` kills all
shells first. Graceful stop measured about 60 ms.

## Resize

View pixels, then columns/rows, then engine resize, then `ResizePseudoConsole`. The first resize is applied
immediately; later ones are coalesced with a 30 ms timer (latest wins). Sizes are clamped to at least 1x1 and
remembered if the console does not exist yet.

The pseudoconsole itself never gets fewer than **two rows** (`kMinConsoleRows`, Phase 14); a pane one row high shows one
row of a two-row console. Reason: the console host of Windows Server 2022 (10.0.20348; not the one of Windows 11 build
26300) throws typed input away when the console was one row high, the prompt did not fit on that row, and the console
grew again: the shell shows an empty prompt and the typed line is gone. Measured on GitHub's `windows-2022` runner with a
program that uses `ConPtySession` alone (input sent after or between the resizes): `1x1, 2x1, 120x30` lost the input in
116 of 120 runs, other one-row widths up to 10 columns in 80 to 100 % of the runs, 20 columns in half to all of them, 80
and 120 columns (the prompt fits) in none; with two and with three rows nothing was lost in 640 runs each. All numbers:
[phase14-report.md](../phase14-report.md).

## Shell discovery

`discoverShells()` finds cmd (`%ComSpec%`/System32), Windows PowerShell (System32\WindowsPowerShell\v1.0) and
pwsh (PATH, Program Files, App Paths), each checked for existence. Only installed shells are offered in the UI.
The environment is injectable for tests.

## Error handling and logging

Failures are `WinError{operation, code, message}`, exposed through `errorOccurred`/`lastError()` and shown in the
status bar and terminal. Lifecycle events (created, started, exited, resize, I/O error, shutdown) are logged; input
and terminal contents are never logged and the environment is not dumped.

## Windows compatibility

Minimum Windows 10 1809 (ConPTY), detected at runtime. Tested on Windows 11 (builds 22631 and 26300) and, through CI, on
Windows Server 2022 (build 20348).

## Findings and limitations

* **Alternate screen**: inbox ConPTY (22631) consumes `ESC[?1049h/l` and redraws the viewport itself, in both default
  and `PSEUDOCONSOLE_PASSTHROUGH_MODE` (accepted, no observable effect; off by default via
  `LocalShellConfig::preferPassthrough`). vim and full-screen scripts render and restore correctly, but the engine
  sees them as primary-screen output (`alternateScreenActive()` is false). Fix path: sideload OpenConsole/conpty.dll.
* **OS handle leak**: bare `CreatePseudoConsole` + `ClosePseudoConsole` leaks one handle per cycle on this build
  (reproduced without our code). Tests allow that baseline.
* **Startup latency**: about 1.3 s for `CreatePseudoConsole` and 1.5 s for `CreateProcess` here (conhost). It runs on
  the I/O thread, so the UI never blocks.
* **Ctrl+C** (byte 0x03) becomes a console CTRL_C_EVENT and interrupts `ping -t` without killing the shell, also when
  this process itself was started with Ctrl+C ignored (see step 6; regression test
  `test_localshell ctrlCWorksWhenThisProcessIgnoresCtrlC`, which sets the inherited state with
  `SetConsoleCtrlHandler(nullptr, TRUE)` and checks the shell's `ConsoleFlags` and the interrupt).
  **Ctrl+Break** is not supported (needs win32-input-mode).
* MSYS programs (Git's vim) need `TERM` set; it is not set globally.
* pwsh is not installed on the dev machine, so its test is skipped.

## Tests

`test_winhandle`, `test_shellconfig` (quoting incl. 3000 random-argument round trips through the real
CommandLineToArgvW, environment, working directory, discovery with a fake machine), `test_conpty` (output, exit codes,
start failures, kill-tree, no orphans, resize, backpressure, handle baseline, stdio isolation, raw UTF-8) and
`test_localshell` (real cmd/PowerShell through the full engine stack: ANSI, Unicode, resize, Ctrl+C, vim, high
output, close).

## Performance baseline

`bench_localshell` (Release, Windows 11 22631): real `cmd.exe` `type` of a generated file, 120x40, 100k-line
scrollback. CPU in Gcycles (`QueryProcessCycleTime`; `GetProcessTimes` under-reports on this machine).

| Workload | Lines | Size | Time | MB/s | CPU (Gcyc) | Peak WS | Max loop gap |
|---|---|---|---|---|---|---|---|
| plain | 100k | 1.1 MiB | 1.92 s | 0.6 | 1.68 | 13.5 MiB | 7 ms |
| ANSI | 100k | 5.4 MiB | 4.36 s | 1.3 | 1.95 | 18.1 MiB | 8 ms |
| Unicode | 100k | 5.8 MiB | 4.54 s | 1.3 | 2.16 | 18.5 MiB | 9 ms |
| plain | 1M | 12.3 MiB | 17.0 s | 0.8 | 13.99 | 18.6 MiB | 8 ms |
| ANSI | 1M | 54.8 MiB | 48.6 s | 1.2 | 21.69 | 19.4 MiB | 18 ms |
| Unicode | 1M | 59.0 MiB | 38.3 s | 1.6 | 22.73 | 20.0 MiB | 8 ms |

Throughput (about 1 MB/s) is bounded by conhost, not by our parser (about 100-130 MB/s, see `performance.md`).
Memory stays flat and the GUI event loop is never starved (worst gap 18 ms).
