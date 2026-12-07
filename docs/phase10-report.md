# Phase 10 report: protocols, file-transfer protocols and automation

(In progress. The targets below were written down before the first measurement of each part and are not edited
afterwards; results are recorded against them in the sections that follow.)

## Targets written before measuring

| # | Part | Target |
|---|---|---|
| T1 | 1.1 | Every CTest entry leaves its console output (stdout+stderr, exit code or crash/timeout reason) on disk; a failed, crashed or hung run keeps a copy that the next ctest run does not delete |
| T2 | 1.1 | `test_recorder`: 200 runs, 8 in parallel, under extra CPU and disk load: 0 failures after any fix (failures before the fix are reported with their count) |
| T3 | 1.2 | `bench_productivity` scenario C (Release), plain text + timestamps at 50 MB/s: 10 of 10 runs keep recording, parse >= 95 % of the offered rate, worst GUI gap <= 100 ms; the other three logging rows stay met |
| T4 | 1.2 | The recorder queue never holds more than its hard cap (64 MiB) per recorder; at the cap it fails visibly as before, it never blocks or slows the terminal |
| T5 | 1.3 | A directory transfer interrupted mid-way resumes every partially transferred file from its verified offset (sha256 equal at the end); dragging a remote file to Explorer completes the drop without waiting for the download |
| T6 | 1.4 | OSC 8 targets survive scrolling into history; history stays within 84-101 bytes per plain line as measured in Phase 1 (`bench_terminal` history fill), and a line with a link costs at most its target length plus 16 bytes extra |

## Part 1: carry-overs and test evidence

| Target | Measured | Result |
|---|---|---|
| T1 log on disk for every entry | `tests/run_test.cmake` wraps all 64 entries; checked with a native access violation (`Access violation`), a Python error and a hung child stopped by the wrapper (`Process terminated due to timeout`): each left `<name>.console.txt` and a copy under `qtest-failures/` | met |
| T2 `test_recorder` stress | before the fix: 193 of 200 passed, 7 failed, all `rejectsInvalidBoundsAndReportsOpenFailure` (`failedSpy.count()` 0: the state was visible before the queued `failed()` signal). After the fix: 200 of 200 passed (8 parallel, 6 CPU burners, 2 fsync writers; `tools/stress_test.py`) | met |
| T3 logging at 50 MB/s, 10 runs | before (old recorder): 9 of 10 runs met every logging row (run 8 missed all four on GUI gaps of 134-198 ms; the queue did not overflow in these runs). After: 10 of 10 runs met all four rows, peak recorder queue 1.2 MiB, worst gap 9.1-27.8 ms | met |
| T3 extra: same runs while two other writers rewrite 64 MiB files with fsync | 7 of 10 met; in 3 runs the 50 MB/s plain-text row reached the 64 MiB cap (63.6 MiB peak) and failed visibly, the terminal kept parsing at 49.9-50.0 MB/s. One run missed a 10 MB/s row on a 167 ms gap with a 1.2 MiB queue (not attributed to the recorder: the old binary showed such gaps without load) | reported (not a target) |
| T4 hard cap | 64 MiB per recorder including data being written (`defaultQueueCapIs64MiB`), never blocks: closing a recorder with 40 MiB queued returned in under 50 ms and the file was completed by the detached worker | met |
| T5 directory resume / virtual drag | folder upload interrupted at 40,256 KiB with 2 of 6 files done, resumed at 43,552 KiB; download at 39,954 KiB, resumed at 43,282 KiB; finished files kept (same inode / creation time), sha256 equal, no partial left. Virtual-file drag: stream handed out after 7 ms, 24 MiB read after 1.3 s, worst GUI gap 9 ms; reads complete while the GUI thread pumps nothing | met (no drop onto a real Explorer window: needs an interactive desktop) |
| T6 OSC 8 in history | 97.1 bytes per 80-column line without links (Phase 1 budget 84-101), 107.6 with one link (+10.5), 123.3 with three; `bench_terminal` alternated with the Phase 9 binary (5 pairs): plain output 214-233 vs 218-235 MB/s, 4 M lines into history 1.28-1.41 vs 1.32-1.39 s | met |

Fixes beyond the targets: a failed log can be started again (Start Logging was disabled after a failure); the recorder
never joins a busy worker on the GUI thread; `abort()` running twice after a failed copy no longer overwrites the resume
record; RIS no longer empties the OSC 8 table (an old line could otherwise have pointed at a newer target).

Part 1 Debug suite with Docker: 64/64 CTest entries passed; QtTest 1139 passed, 0 failed, 2 skipped
(`test_localshell::realVimWhenAvailable`, `test_localshell::pwshWhenInstalled`: not installed).

## Part 2: session types beyond Local and SSH

* Model, schema v10 (rebuild of `sessions` with foreign keys off and `foreign_key_check` before commit; new
  `telnet_settings`, `raw_settings`, `serial_settings`), repository, validation (COM1-COM256 only; stop-bit/data-bit
  combinations; warning for a saved secret over an unencrypted protocol), export/import format 2 (version 1 still read),
  editor pages, Quick Connect protocol selector with Save As, Sessions dock and menu entries, `--session` and workspace
  restore (no change needed: panes store only the saved session id).
* `src/conn`: `StreamTransport` (one worker per connection, 1 MiB staging high-water mark, pause on session backlog,
  bounded stop), `TcpDevice` over the Winsock helpers now in `st_net`, raw TCP, a conservative Telnet baseline (refuses
  all options; full negotiation is Part 3), serial over a `SerialPort` interface with the Win32 port behind it.
* Reconnect: the Phase 9 policy unchanged; a remote close within 2 s of the user's own input is a normal end, any other
  close is unexpected. A saved secret is dropped when the session's protocol changes.
* Tests added: `test_conn` (12), `test_conn_ui` (9), `test_migrations::version10RebuildsSessionsWithoutLosingChildRows`,
  three in `test_sessions`, one in `test_portability`. Measured: a black-holed connect with a 1 s timeout ended after
  1,056 ms (`ConnectTimeout`); cancel during a connect took 61 ms; while output was paused the transport read 0 bytes of a
  64 MiB flood, then delivered all of it.
* Part 2 Debug suite with Docker: 66/66 CTest entries passed; QtTest 1165 passed, 0 failed, 2 skipped (the same two).

## Part 3: Telnet and raw TCP

* `telnet::TelnetProtocol`: RFC 854/855 with the RFC 1143 Q method per option and side; ECHO, SGA, BINARY accepted from
  the server; NAWS, TTYPE, SGA, BINARY offered; NEW-ENVIRON refused by default (an explicit setting answers with an empty
  list); unknown options refused; an option is frozen after 32 changes; subnegotiations bounded to 1 KiB; IAC doubling and
  the NVT CR rules; a terminal-type setting cannot inject protocol bytes. NAWS is sent when enabled and after resizes.
* A permanent "Not encrypted" strip on every Telnet and raw TCP pane; a saved secret in a logon action over an
  unencrypted connection needs a confirmation (default: don't send); validation warns when such a step is saved; no
  automatic login.
* Tests: `test_telnet` (13, Python double `tests/telnet/telnet_double.py`, IPv4 and IPv6), `test_telnet_docker` (7,
  busybox telnetd: NAWS and resize, vim, less, tmux, exit), `test_conn_ui` (+2: indicator, secret confirmation),
  `fuzz_telnet_replay` (CTest) and `fuzz_telnet` (libFuzzer via MSVC `/fsanitize=fuzzer`, first trial 516,036 runs in
  21 s). A 2,000-command toggle storm was answered 67 times; a 1.5 s connect timeout to a black-holed address ended after
  1,549 ms.
* Downloaded (Alpine 3.20 packages, as allowed): `busybox-extras 1.36.1-r31` (telnetd) and `socat 1.8.0.0-r0`.
  `lrzsz` is not packaged for Alpine (3.20, edge main, community and testing were searched); see Part 5.
* Not covered by Docker: TTYPE. busybox telnetd, the only telnetd Alpine packages, never asks for the terminal type
  (TERM stays `dumb`), so the Docker test sets TERM after login; TTYPE is verified against the double only.
* Part 3 Debug suite with Docker: 68 of 69 CTest entries passed (QtTest 1185 passed, 1 failed, 2 skipped). `test_telnet::serverCloseAndReconnect` failed once:
  the double closed its socket without reading the client's negotiation, Windows answered with a reset and dropped the
  unread "bye". The double now closes in order (shutdown, drain); 30 of 30 parallel runs passed afterwards.

## Part 4: serial ports

* Windows COM ports through overlapped I/O (`WinSerialPort` behind the `SerialPort` interface, `SerialDevice` on the
  `StreamTransport` worker): enumeration with friendly names (SetupAPI "Ports" class plus `SERIALCOMM`), baud/data/
  parity/stop bits, flow control none/RTS-CTS/XON-XOFF, DTR/RTS at open and while connected, Send Break, hot-unplug
  detection with the reconnect bar, "COM3 is in use by another program" (not retried). Serial Line submenu in the
  Terminal menu and three command-palette actions (Serial DTR, Serial RTS, Send Break); the port list fills the session
  editor and Quick Connect.
* **No real or virtual COM port was exercised.** This machine has no serial adapter and no virtual COM driver
  (`SERIALCOMM` does not exist; enumeration returned 0 ports in 14 ms), and a driver such as com0com needs administrator
  rights. All behaviour is verified against the in-process double (`tests/unit/serial_double.h`: overlapped pending
  reads and writes, partial writes, error codes, unplug while idle and while an operation is pending). The Win32 calls
  are covered only by the manual checklist in [protocols/serial.md](protocols/serial.md).
* Tests: `test_serial` (10 test functions): open errors with their messages, configuration and line requests reaching the
  port, pending reads in order, partial and pending writes continued, a failing read after data, unplug while idle
  detected after 1,052 ms, a stuck read closed in 15 ms, the reconnect bar after unplug and a continued session after
  replug, the main-window Serial Line actions, enumeration filtering and order.
* Part 4 Debug suite with Docker: 70/70 CTest entries passed; QtTest 1198 passed, 0 failed, 2 skipped (the same two:
  `test_localshell::realVimWhenAvailable`, `pwshWhenInstalled`).
