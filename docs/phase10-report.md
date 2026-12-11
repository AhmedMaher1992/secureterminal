# Phase 10 report: protocols, file-transfer protocols and automation

Phase 10 in seven parts: test evidence and carry-overs (Part 1), Telnet, raw TCP and serial sessions (Parts 2-4),
X/Y/ZMODEM transfers in the terminal (Part 5), macros, recording and the button bar (Part 6), verification (Part 7).
The targets below were written down before the first measurement of each part and are not edited afterwards; results
are recorded against them in the sections that follow, and the final numbers are in Part 7. One target is missed: T8
over Telnet (open item 1). Commits: 565ef70, 1409a47, 129c4fe, 335b463 (Parts 1-4), c081cc0 (Part 5), 1f7bc6c (Part 6)
and the Part 7 commit.

## Targets written before measuring

| # | Part | Target |
|---|---|---|
| T1 | 1.1 | Every CTest entry leaves its console output (stdout+stderr, exit code or crash/timeout reason) on disk; a failed, crashed or hung run keeps a copy that the next ctest run does not delete |
| T2 | 1.1 | `test_recorder`: 200 runs, 8 in parallel, under extra CPU and disk load: 0 failures after any fix (failures before the fix are reported with their count) |
| T3 | 1.2 | `bench_productivity` scenario C (Release), plain text + timestamps at 50 MB/s: 10 of 10 runs keep recording, parse >= 95 % of the offered rate, worst GUI gap <= 100 ms; the other three logging rows stay met |
| T4 | 1.2 | The recorder queue never holds more than its hard cap (64 MiB) per recorder; at the cap it fails visibly as before, it never blocks or slows the terminal |
| T5 | 1.3 | A directory transfer interrupted mid-way resumes every partially transferred file from its verified offset (sha256 equal at the end); dragging a remote file to Explorer completes the drop without waiting for the download |
| T6 | 1.4 | OSC 8 targets survive scrolling into history; history stays within 84-101 bytes per plain line as measured in Phase 1 (`bench_terminal` history fill), and a line with a link costs at most its target length plus 16 bytes extra |
| T7 | 5 | ZMODEM against lrzsz in the Docker container, Debug build, engine time (first to last protocol byte): download and upload over SSH >= 10 MiB/s, over Telnet >= 8 MiB/s, at 64 MiB and (SSH) 1 GiB, sha256 equal on both ends. Written 2026-12-07 after Step 0, before the next measurement |
| T8 | 5 | Fixed cost of one ZMODEM transfer (from typing `sz` to the pane being back in terminal mode, minus the time the data needs at the T7 rate) <= 150 ms; a 1 MiB download over SSH completes in <= 0.4 s |
| T9 | 5 | After any end (done, cancelled here or remotely, failed, refused, hostile input) the pane is back in terminal mode within 5.5 s (the 5 s drain limit), the remote program was sent the cancel sequence (except after Done or a remote cancel) and the shell answers a typed command within 10 s |
| T10 | 5 | X/YMODEM have no speed target (one block per round trip): they complete with sha256 equal, and their rate is reported |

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

## Part 5: X/Y/ZMODEM

### Step 0: state at the start of the completion run (before any change)

Full Debug build, then `ctest -R "^(test_xfer|test_xfer_ui|fuzz_xmodem_replay|fuzz_zmodem_replay|test_xfer_docker)$"`
(log: `build/p10/step0.txt`, QtTest logs in `build/p10/step0-qtest/`):

| Suite | Result |
|---|---|
| `test_xfer` | 19 passed, 0 failed, 0 skipped |
| `test_xfer_ui` | 12 passed, 0 failed, 0 skipped |
| `fuzz_xmodem_replay`, `fuzz_zmodem_replay` | passed |
| `test_xfer_docker` | 3 passed, 4 failed, 0 skipped: `oneGibRoundTripOverSsh` (download 1 GiB passed at 15.91 MiB/s, the upload back failed), `xAndYmodemFromTheMenu` (YMODEM upload: "the receiver did not start within 60 s"), `interruptedTransfersResume` (the shell did not answer after the receiver was killed during an upload), `hostileRemoteStreams` (a hex-header ZFILE was never offered) |

Two stale containers were running (`securet-sshd-28740-*`, created 14:18, and `securet-sshd-39856-*`, created 04:16);
neither owning process existed. The fixture removed containers only from `stop()` and its destructor, which a test
process killed by a timeout (or a `docker rm` that failed without a message) never runs. The fixture now removes
`securet-test` containers and networks whose owning process (the PID in the name) is gone, once per test process, and
reports a failed removal; the Step 0 run removed both ("removed orphaned test container ... (its test process is gone)").

### Defects found and fixed in the product (each with a test that failed before the fix)

| Defect | Cause | Fix | Test |
|---|---|---|---|
| Every ZMODEM upload that took longer than 10 s failed against lrz (Step 0: the 1 GiB upload; reproduced at 28 MB of 400 MiB) | While streaming, the sender's block timeout repeated its last header into the data stream; lrz saw a damaged packet and asked to resume | No timeout repeats while streaming (the receiver answers only on errors) | `test_xfer::longStreamingNeverInterruptsTheData` |
| After one damaged packet, lrz gave up with a cancel | lrz asks to resume (ZRPOS) several times; the sender restarted for every copy, each restart damaging the previous one | Copies of a ZRPOS for the position just restarted at are ignored for max(1 s, 3 round trips); at most 10 restarts per position | `test_xfer::duplicatedResumeRequestsDoNotCauseAStorm` |
| A 1 MiB ZMODEM download took 1.24 s (Step 0), the shell prompt after a transfer was lost | lsz exits after ZFIN without "OO"; the receiver waited 1 s for it and swallowed the prompt | The first byte after ZFIN that is not "O" or a header ends the session; everything after the protocol end goes to the screen | `test_xfer::sessionEndHandsTheRestBackToTheTerminal`, `test_xfer_ui::remoteSendIsOfferedConfirmedAndReceived` (REMOTE-PROMPT) |
| A ZFILE or ZDATA sent with a hex header was never offered (hostile test, Step 0) | The hex header's CR LF XON trailer was read as the first data bytes | The decoder skips exactly that trailer (CR, LF, optional XON) | `test_xfer::hexHeadersBeforeDataAreAccepted` |
| YMODEM upload to rb never started (Step 0) | This lrb build sends its first 'C' only after a byte arrived | The X/YMODEM sender starts with one NUL (line noise to any receiver); a 'C' or NAK that arrived just before the user chose Send starts the send | `test_xfer_docker::xAndYmodemFromTheMenu` |
| The remote shell did not answer after a cancel (Step 0) | lsz needs more than the 5 CAN we sent while streaming (it consumes one before checking) | 10 CAN + 10 backspaces everywhere, as lrzsz sends; every end other than Done or a remote cancel sends it (`Engine::ensureRemoteStopped`) | `test_xfer_docker::interruptedTransfersResume` |
| After a cancel, megabytes of queued transfer data still reached the remote shell | Data already handed to the transport was sent after the cancel | Unsent transfer data is dropped before the cancel sequence (`TerminalTransport::discardPendingWrite`) | `test_xfer_docker::interruptedTransfersResume` |
| Raw TCP / serial "received LF as CR LF" would corrupt received files | The mapping ran in the transport before the transfer saw the bytes | `TerminalTransport::setBinaryMode` while a transfer runs | `test_xfer_ui::remoteSendIsOfferedConfirmedAndReceived` (runs with the mapping on) |
| The summary showed the last file's bytes and an instantaneous rate | Per-file counters | Batch totals (`Progress::bytesCompleted`), rate = bytes that travelled / elapsed | `test_xfer_docker` summary lines |

### Rules of the original Part 5, each with a test that fails without it

Checked by mutation (`build/p10/mutations-final.txt`): the rule was removed from the product, the test was built and
run, and the source restored afterwards.

| Rule | Mutation | Test | Result |
|---|---|---|---|
| Received bytes bypass the terminal during a transfer | the filter returns the data to the terminal | `test_xfer_ui::remoteSendIsOfferedConfirmedAndReceived` | fails as required |
| Keyboard and broadcast input skip the pane | the three guards removed (session `sendBytes`, terminal replies, the controller's keyboard/paste routing) | `test_xfer_ui::inputAndBroadcastSkipTheTransferPane` | fails as required (removing only two of the three did not make it fail: the rule is enforced in depth) |
| Receiving needs a confirmation that shows names and destination | every offered file answered Overwrite without asking | `test_xfer_ui::existingFileIsNotReplacedUnasked` | fails as required |
| Remote names go through the SFTP sanitisation | the raw remote name used | `test_xfer_ui::hostileRemoteNamesAreRefused` | fails as required |
| A remote-initiated send reads only picked files | the source adds the picked file's folder | `test_xfer_ui::remoteReceiveGetsOnlyThePickedFiles` | fails as required |
| ZCOMMAND is always refused | ZCOMMAND ignored instead of refused | `test_xfer::hostileZmodemInputIsRefused` | fails as required |
| (fix) no header repeated into streaming data | streaming timeout repeats the header again | `test_xfer::longStreamingNeverInterruptsTheData` | fails as required |
| (fix) ZRPOS copies do not restart | copies restart again | `test_xfer::duplicatedResumeRequestsDoNotCauseAStorm` | fails as required |
| (fix) output after the protocol end is shown | trailing bytes dropped | `test_xfer_ui::remoteSendIsOfferedConfirmedAndReceived` | fails as required |

The questions themselves (`TerminalTransferDialogs::defaults`) are checked by
`test_xfer_ui::defaultQuestionsShowNameDestinationAndSafeDefaults` (the file question names the file and the folder;
the default for an existing file is Skip, for an offer Decline).

### lrzsz limitation (not fixed: outside the product)

lrb and lrx (this lrzsz build) take every data block and never answer the final EOT. Shown without SecureTerminal:
`socat EXEC:"lsx -k s.bin",pty,raw,echo=0 EXEC:"lrx x.bin",pty,raw,echo=0` wrote all 262,144 bytes and was still
waiting after 60 s; `lsb -> lrb` did not start in 120 s; `lsz -> lrz` completed at once. The test therefore checks that
every byte arrived (sha256) and records the missing end handshake as an expected failure (XFAIL, twice: YMODEM and
XMODEM upload).

### Defects found during the gate runs (each with a test that failed before the fix)

| Defect | Cause | Fix | Test |
|---|---|---|---|
| An XMODEM upload to lrx spent 13 s before its first block got through | The sender's start-up NUL arrived together with block 1; lrx took the NUL for line noise, purged its input (block 1 with it) and asked again with 'C'; while waiting for block 1's ACK the sender ignored 'C' and waited for its block timeout | While block 1 waits for its ACK, a 'C' from a CRC receiver repeats block 1 at once (as lsz does) | `test_xfer::xmodemResendsTheFirstBlockOnARepeatedRequest` (failed before: no output after the second 'C'); XMODEM upload 1 MiB 14.82 s before, 1.36-1.81 s after |
| The cancel sequence was not reported by `TerminalTransfer::traffic` | `stopRemote()` wrote it without emitting the signal that documents every byte exchanged | Emitted | `test_xfer_docker` (the T9 probe reads it) |
| `test_xfer_ui::hostileRemoteNamesAreRefused` failed in the first gate run | The test checked `%TEMP%\escape.txt`; the M4 mutation run (sanitisation removed) had left that file there | The test now receives two levels below its own temporary directory, so an escape could only land inside it | passes (14 of 14) |

The `%TEMP%\escape.txt` left by the mutation run (1 byte, written 2026-12-07 18:30) is outside build output and was not
deleted.

### Measurement method: QtTest's wait was in every round trip

The first measurements (Step 0 and the gate run below) waited for the end of a transfer with `QTest::qWaitFor`, which
sleeps the GUI thread for 10 ms between its checks. Every protocol step that needs the GUI thread (each round trip, each
delivery of received data) waited for that sleep: a 1 MiB download (two files, eight round trips) showed 0.32 s and
X/YMODEM 20 ms per 1 KiB block. The application's event loop does not sleep. `test_xfer_docker` now waits in a
`QEventLoop` that the transfer's own signals end (`waitActive`, `waitProgress`); the product was not changed for this.
With that wait, the same 1 MiB download takes 0.09-0.11 s and X/YMODEM about 2 ms per block. The traces
(`ST_XFER_TRACE=1`, `build/p10/trace1.txt`) show both.

### Gate runs

1. `build/p10/part5-debug.txt` (full Debug suite with Docker, before the fixes above): 66 of 75 passed, 9 failed. The
   machine was saturated during the run: one Firefox process used about 15 of 20 logical cores (76 CPU-seconds in
   5 s, measured afterwards). ZMODEM ran at 1.2-2.2 MiB/s, YMODEM 1 MiB took 72 s, the run took 5,956 s. Failed:
   `test_ssh_integration`, `test_ssh_realworld`, `test_sftp_ui`, `test_agent_docker`, `test_session`, `test_conpty`,
   `test_localshell` (time limits and sessions that never became ready), `test_xfer_docker` (both 1 GiB rows hit the
   900 s limit, then the 2,400 s CTest timeout killed the suite and left container `securet-sshd-37428-*` behind; the
   next run's reaper removed it) and `test_xfer_ui` (the leftover file above). QtTest: 1,216 passed, 12 failed,
   3 skipped. Not counted as a result.
2. `build/p10/part5-debug2.txt` (the user closed Firefox; Docker Desktop's window and the Everything indexer still used
   about 2.5 cores): **75 of 75 passed** in 1,169 s. QtTest totals over 68 suites: 1,245 passed, 0 failed, 2 skipped
   (`test_localshell`: vim.exe and pwsh.exe are not installed), 2 expected failures (XFAIL: the lrzsz EOT limitation,
   YMODEM and XMODEM upload).
3. After the fixes above: `test_xfer` 24/24, `test_xfer_ui` 14/14, `test_xfer_docker` 10/10 (2 XFAIL), 0 skipped;
   `fuzz_xmodem_replay` and `fuzz_zmodem_replay` passed (`build/p10/part5-final-xfer.txt`, `part5-final-fuzz.txt`).
   The changes since run 2 are limited to `src/xfer/Xmodem.cpp` (one condition) and `src/ui/TerminalTransfer.cpp`
   (one signal); the full suites run again in Part 7.

### Results against T7-T10

ZMODEM engine rate (first to last protocol byte) in MiB/s, Debug build, lrzsz in Docker, sha256 equal on both ends in
every run. Three runs with the event-loop wait (`xferdocker-final`, `xfer-t9`, `part5-final-xfer`); the gate run 2
(QtTest wait) for comparison.

| Transfer | Target | Runs with event-loop wait (min-max) | Gate run 2 | T7 |
|---|---|---|---|---|
| SSH download 64 MiB | >= 10 | 14.18-15.87 | 15.79 | met |
| SSH upload 64 MiB | >= 10 | 18.61-24.41 | 15.33 | met |
| SSH download 1 GiB | >= 10 | 12.40-15.97 | 16.41 | met |
| SSH upload 1 GiB | >= 10 | 20.92-24.33 | 16.37 | met |
| Telnet download 64 MiB | >= 8 | 10.22-12.40 | 12.89 | met |
| Telnet upload 64 MiB | >= 8 | 8.89-12.93 | 12.28 | met |
| Telnet download 1 GiB | >= 8 | 9.34-13.46 | 13.24 | met |
| Telnet upload 1 GiB | >= 8 | 12.72-14.05 | 12.56 | met |

The spread between runs (up to 1.5x on one row) follows the machine: the receiving side writes every byte to disk under
Defender real-time protection (enabled; checked read-only), and Docker Desktop shares the same cores. The lowest value
of each row is above its target.

**T8** (fixed cost <= 150 ms; 1 MiB over SSH <= 0.4 s). The 1 MiB case is a two-file batch (1 MiB and a 41-byte file:
eight protocol round trips). Fixed cost = total from typing `sz` to terminal mode, minus 1 MiB at the same run's 64 MiB
rate.

| | Total | Fixed cost | Target |
|---|---|---|---|
| SSH, 1 MiB | 0.09-0.11 s | 27-43 ms | met (both parts) |
| Telnet, 1 MiB | 0.23-0.27 s | 148-172 ms (148, 149, 158, 172 in four runs) | **missed in 2 of 4 runs** |

The Telnet trace shows where the time goes: the start (`sz` typed to the first ZRQINIT) takes 44-48 ms instead of
3-7 ms over SSH, and twice a small packet from the remote side (the second file's ZEOF, then ZFIN) arrives 42-43 ms
after the packet before it, while nothing is outstanding on our side. Same container, same lsz, same Docker port
proxy: over SSH these steps take 1-2 ms. That is the remote writer's Nagle algorithm waiting for a delayed ACK (40 ms
on Linux): busybox telnetd does not set TCP_NODELAY, and its TCP peer is Docker's port proxy, not SecureTerminal (our
side sets TCP_NODELAY already). The end on our side takes 2-5 ms. There is no change in the product that removes a
delay inside the server and its proxy; the miss stays open (see open items). The fixed 1 s end delay found in Step 0
(lsz without "OO") is gone: the end now takes 1-12 ms.

**T9** (back in terminal mode <= 5.5 s, cancel sequence sent, shell answers <= 10 s): met. Measured by `EndProbe` in
`test_xfer_docker` (XFER-END lines), two runs (`xfer-t9`, `part5-final-xfer`):

| End | Terminal mode after | Cancel sequence | Shell answered after |
|---|---|---|---|
| Download cancelled here, SSH / Telnet | 322-738 ms / 777-780 ms | sent | 31-61 ms / 62-77 ms |
| Upload cancelled after the remote receiver was killed, SSH / Telnet | 323-328 ms / 349-366 ms | sent | after Ctrl+C (the remainder already inside the SSH channel and the remote pty reaches the shell; see xfer.md) |
| ZCOMMAND refused, SSH / Telnet | 318-321 ms / 312-317 ms | sent | the replay script holds the shell for 3 s by design; answered within the 30 s check |
| Garbage after ZRQINIT, cancelled here, SSH / Telnet | 302-319 ms / 301-313 ms | sent | as above |
| Done (path-name replay, received as `evil.txt`) | - | not sent (checked) | answered |

A cancel from the remote side is covered by `test_xfer_ui::cancelDuringATransferStopsBothSides` (terminal mode within
its 5 s check).

**T10** (X/YMODEM complete with sha256 equal, rate reported): met for the data (sha256 equal in all four directions);
the two uploads end with the known lrzsz EOT limitation (XFAIL). Rates over SSH, 1 MiB in 1K blocks: YMODEM download
0.39-0.44, upload 0.49-0.60; XMODEM download 0.43-0.61, upload 0.55-0.74 MiB/s (after the 'C' fix; 0.07 before).

### Resume and hostile input over SSH and Telnet

`interruptedTransfersResume`: download cancelled after > 20 MiB, sent again and resumed from the kept part after the
ZCRC check (SSH: kept 37,060,608 bytes, resumed from 37,060,608; Telnet: 35,090,432 / 35,090,432); upload interrupted
by killing lrz once the remote file held > 8 MiB, then `rz -r` resumed (SSH 9,109,504 / 9,109,504; Telnet
9,175,040 / 9,175,040). sha256 equal at the end in all four cases. `hostileRemoteStreams`: ZCOMMAND refused and
`/tmp/pwned` not created; `../../../evil.txt` received as `evil.txt` in the chosen folder only; garbage after a ZRQINIT
cancelled and the pane usable. Both protocols.

### Downloads in Part 5

* `https://ohse.de/uwe/releases/lrzsz-0.12.20.tar.gz`, 280,938 bytes, SHA-256
  `c28b36b14bddb014d9e9c97c52459852f97bd405f89113f30bee45ed92728ff1` (checked by `sha256sum -c` in the Dockerfile; the
  build fails on a mismatch). Built from source in the test image because Alpine 3.20 does not package lrzsz.
* Alpine 3.20 `build-base` (the compiler toolchain meta-package) from the Alpine package mirrors, installed as the
  virtual package `.lrzsz-build` and removed again in the same image layer: the test image does not contain it. The
  resolved package list was not captured in a log at the time, and checking it now would need network access.
* Nothing else; all later image builds used the layer cache (`ST_TEST_DOCKER_OFFLINE=1`).

## Part 6: macros, recording and the button bar

Design and security review: `docs/sessions/macros.md`. Summary:

* **Model** (`sessions/Model.h`): `Macro` (name, description, up to 256 `MacroStep`s: send text, send key, wait for text
  or regex with timeout, pause, send the pane's saved password by reference, stop) and `MacroButton` (global or one
  session; runs a macro or sends text). Validation (`sessions/Validation.cpp`) keeps steps to the vocabulary and its
  limits; wait patterns go through the same compile-and-time check as highlight patterns.
* **Storage**: migration 11 (`macros`, `macro_steps`, `macro_buttons`; CHECKs: a credential step holds no text, a
  button has exactly one action; CASCADE from sessions and macros). `MacroRepository`, `ButtonRepository`,
  `SessionManager::{list,get,create,update,delete}Macro` and `...Button`, change notifications `Macros` / `Buttons`.
* **Export/import**: format 3 (macros by kind, buttons by session key and macro name, a key per session); 1 and 2 still
  read; never a secret or a credential reference; the preview treats macros like profiles (same name and steps:
  already there; different: conflict, skipped by default) and identical global buttons as already there.
* **Runner** (`ui/MacroRunner`): one per pane, owned by `WorkspaceController`, built like `LogonRunner` (it reuses its
  escape-stripping and its match/consume/timeout model). Cancel and the status bar above the terminal (`PaneFrame`).
  Writes only to its own pane. Refused while a transfer owns the pane, cancelled when one starts, checked before every
  send. The unencrypted-connection question before a saved password (shared with logon actions:
  `WorkspaceController::confirmCleartextSecret`).
* **Recorder** (`ui/MacroRecorder`): typed and pasted input of the recording pane, tapped in
  `WorkspaceController::routeKeyboardInput` / `routePasteInput`; every input is checked against the secret-prompt
  guard and dropped (only counted) at a password prompt. Stopping opens the review (the macro editor with a note);
  nothing is stored before Save.
* **Button bar** (`ui/ButtonBar`): global buttons, then the active session's; right-click Run on Several Panes / Edit /
  Delete; "+" for New Button and Manage. Palette: "Button: x", "Macro: Run "x"", "Macro: Run "x" on Several Panes...",
  and the Macros actions (Start Recording, Stop Recording and Review, Cancel the Running Macro, Manage, View: Button
  Bar). Several panes only through `TargetDialog`: active pane checked, broadcast warning from two panes on, default
  Cancel.

### Change to an existing rule

The secret-prompt guard (`isSensitivePrompt`, used by broadcast input since Phase 5 and now by the recorder) only
recognised lines ending in "password:", "passphrase:", "verification code:" or "one-time code:". sudo's
"[sudo] password for alice:" and ssh's "Enter passphrase for key '...':" were not detected, so broadcast input was not
suspended there either. It now also matches a line that contains "password for " or "passphrase for " and ends with
":". Found by `test_macro_ui::recordingSkipsSecretPromptsAndIsReviewed` (failed before the change: no input was counted
as skipped).

### Tests

| Suite | Result (Debug) |
|---|---|
| `test_macros` | 8 passed (6 tests), 0 failed, 0 skipped |
| `test_macro_runner` | 12 passed (10 tests), 0 failed, 0 skipped |
| `test_macro_ui` | 8 passed (6 tests), 0 failed, 0 skipped |
| `test_portability` | updated for format 3 (version 4 is now the refused "newer" one) |

Full Debug suite with Docker after Part 6 (`build/p10/part6-debug.txt`): **78 of 78 passed** in 1,026 s; QtTest totals
over 71 suites: 1,274 passed, 0 failed, 2 skipped (`test_localshell`: vim.exe and pwsh.exe not installed), 2 XFAIL
(lrzsz EOT, Part 5).

### Rules of Part 6, each with a test that fails without it

Checked by mutation (`build/p10/mutations-p6.txt`), source restored after each:

| Rule | Mutation | Test | Result |
|---|---|---|---|
| The recorder never keeps input typed at a secret prompt | input at the prompt is counted but recorded | `test_macro_runner::inputAtASecretPromptIsNeverRecorded` | fails as required |
| The recording pane asks the guard for every input | the controller passes "no prompt" | `test_macro_ui::recordingSkipsSecretPromptsAndIsReviewed` | fails as required |
| A credential step over an unencrypted connection asks first | the question is not installed | `test_macro_ui::credentialStepsAskBeforeCleartext` | fails as required |
| A macro never runs while a file transfer owns the pane | the start refusal, the cancel on transfer start and the runner's check removed | `test_macro_ui::fileTransfersAndMacrosNeverOverlap` | fails as required |
| Other panes only through an explicit choice | a click acts on every connected pane | `test_macro_ui::severalPanesNeedAnExplicitChoiceWithTheWarning` | fails as required |
| A credential step holds no text (validation) | the check removed | `test_macros::validationKeepsMacrosToTheVocabulary` | fails as required |
| An imported credential step with text is refused | the importer check removed | `test_macros::hostileImportsAreRefused` | fails as required |

### Environment events during Part 6

* Microsoft Defender quarantined `build\tests\Debug\test_macro_ui.exe` three times as it was linked
  (`Trojan:Win64/MeduzaStealer.BSA!MTB`, a machine-learning detection; 2026-12-07 22:36-22:37). The test records
  keystrokes, reads a saved secret and opens sockets in one executable. No other binary was flagged. The user added a
  Defender exclusion for the build directory; nothing on the machine was changed by the agent.
* Docker Desktop had restarted (2026-12-09 12:04) and held no containers; `securet-keepalive` was recreated from the
  local `alpine:3.20` image with `--pull never`. No network access.

## Part 7: verification

All logs are in `build/p10/` (not checked in).

### Builds and suites

| Run | Command | Result |
|---|---|---|
| werror Debug | `cmake --build --preset werror` | 372/372 targets, no warnings (`werror-debug.txt`) |
| werror Release | `cmake --build --preset werror-release` | 372/372 targets, no warnings (`werror-release.txt`) |
| Debug, full suite, Docker running | `ctest --preset debug` | **78/78 passed** in 978 s; QtTest over 71 suites: 1,274 passed, 0 failed, 2 skipped, 2 XFAIL (`part7-debug.txt`) |
| Release, full suite, Docker running (first run) | `ctest --preset release` | 77/78: `test_xfer_docker` failed after Docker Desktop's engine stopped answering in the middle of the run ("Internal Server Error" for every API call; the 1 GiB Telnet upload stopped, every later test could not start its container, cleanup could not remove it). Transfer rates were low from its first transfer (64 MiB over SSH 8.6 MiB/s against 16.5 in Debug). QtTest 1,268 passed, 6 failed, 2 skipped (`part7-release.txt`). Not counted; the user restarted Docker Desktop |
| Release, full suite, Docker running (second run) | `ctest --preset release` | **78/78 passed** in 801 s; QtTest over 71 suites: 1,274 passed, 0 failed, 2 skipped, 2 XFAIL (`part7-release2.txt`). ZMODEM engine rates in Release: SSH 64 MiB down 44.14 / up 33.68, 1 GiB down 48.46 / up 28.19; Telnet 64 MiB down 30.16 / up 16.94, 1 GiB down 28.20 / up 10.63 MiB/s |
| ASan, every suite touched in Phase 10 | `ctest --preset asan -R ...` (25 entries: `test_conn`, `test_conn_ui`, `test_highlight`, `test_logon`, `test_macro_runner`, `test_macro_ui`, `test_macros`, `test_migrations`, `test_portability`, `test_recorder`, `test_scrollback`, `test_serial`, `test_session`, `test_sessions`, `test_sftp_resume_docker`, `test_sftp_ui`, `test_telnet`, `test_telnet_docker`, `test_virtual_drag`, `test_xfer`, `test_xfer_docker`, `test_xfer_ui`, `fuzz_telnet_replay`, `fuzz_xmodem_replay`, `fuzz_zmodem_replay`) | first run 24/25: `test_portability` stopped with a stack-use-after-scope (below); after the fix 7/7 passed. QtTest: 345 passed in the 24 suites plus 7 in `test_portability`, 0 failed, 0 skipped (`part7-asan.txt`, `part7-asan-portability.txt`) |

Skips in every run: `test_localshell::realVimWhenAvailable` (vim.exe not installed) and
`test_localshell::pwshWhenInstalled` (PowerShell 7 not installed). XFAIL: the two lrzsz EOT checks (Part 5).

### Defect found by ASan

`st::sessions::Result<T>::value() &&` returned `T&&`. `for (const auto& s : manager.listSessions().value())` therefore
iterated a reference into the temporary `Result`, which is destroyed before the loop body runs (only the reference was
bound, so no lifetime extension). Two loops in `test_portability` did this (stack-use-after-scope in
`phase10SessionsRoundTripAndHostilePortsAreRefused`, a test from Part 2); no product code used the pattern. Fixed in the
type: `value() &&` now returns `T` by value (moved out), which makes such loops and `const auto& x = f().value();`
safe. The Debug and Release runs above include the fix.

### Fuzzing (libFuzzer via MSVC `/fsanitize=fuzzer` on an ASan Release build, preset `fuzz`)

| Target | Time | Runs | Runs/s | Coverage features | Corpus | Crashes, leaks, timeouts |
|---|---|---|---|---|---|---|
| `fuzz_telnet` | 621 s | 4,979,523 | 8,018 | 377 | 100 inputs, 30 KB | none (no artifacts) |
| `fuzz_xmodem` | 621 s | 874,621 | 1,408 | 935 | 181 inputs, 53 KB | none |
| `fuzz_zmodem` | 621 s | 794,564 | 1,279 | 790 | 189 inputs, 120 KB | none |

Run in parallel with `-max_total_time=620 -rss_limit_mb=2048`, peak RSS 505-594 MB; corpora and logs in
`build/p10/fuzz-<name>/`. The invariants checked on every input are listed in Part 3 (Telnet) and Part 5 (engines:
receiver chunk invariance, bounded output, written bytes never more than the input, nothing written for a refused file,
detector offsets).

### Measured numbers against the targets

| Target | Measured (final Debug run unless noted) | Result |
|---|---|---|
| T1-T6 | Part 1 table | met (T5: no drop onto a real Explorer window) |
| T7 ZMODEM engine rate | SSH 64 MiB down 16.48 / up 28.00, 1 GiB down 16.14 / up 27.09; Telnet 64 MiB down 12.86 / up 13.86, 1 GiB down 13.56 / up 14.35 MiB/s (targets 10 and 8); range over all runs with the event-loop wait in Part 5 | met in every run on a quiet machine |
| T8 fixed cost | SSH 1 MiB 0.10 s, fixed cost 40 ms (101 ms minus 61 ms of data at 16.48 MiB/s); Telnet 0.26 s, fixed cost 182 ms (with this run's 12.86 MiB/s). Release run: Telnet 0.17 s, fixed cost 137 ms | SSH met; **Telnet missed in Debug** (148-182 ms over five Debug runs; target 150; T8 names no build and is reported here, like T7, for Debug), 137 ms in Release |
| T9 back to terminal mode | 309-740 ms in this run (301-780 ms over all three runs with the probe); cancel sequence sent in every non-Done end and never after Done; shell answered 26-75 ms | met |
| T10 X/YMODEM | sha256 equal in all four directions; this run 0.41-0.73 MiB/s (0.39-0.74 over all runs) | met (uploads end with the lrzsz EOT XFAIL) |

### What could not be exercised on this machine

* **Serial hardware.** No serial adapter and no virtual COM driver (installing com0com needs administrator rights and was
  not done). Serial behaviour is verified against the in-process double only; the Win32 calls follow the manual
  checklist in `docs/protocols/serial.md`.
* **TTYPE against a real telnetd.** busybox telnetd (the only telnetd Alpine packages) never asks for the terminal type;
  TTYPE is verified against the scripted double.
* **A drop onto a real Explorer window.** The virtual-file drag is tested through the COM data object and a drop target
  in the test; a drop onto Explorer needs an interactive desktop session.
* X/YMODEM uploads to lrzsz complete their data but not the end handshake (lrb/lrx never answer EOT, shown without
  SecureTerminal too); a receiver that answers EOT was only exercised in-process (`test_xfer`, `test_xfer_ui`).

### Everything downloaded in Phase 10

* Part 3: Alpine 3.20 packages `busybox-extras 1.36.1-r31` (telnetd) and `socat 1.8.0.0-r0` into the test image.
* Part 5: `https://ohse.de/uwe/releases/lrzsz-0.12.20.tar.gz` (280,938 bytes, SHA-256 `c28b36b1...92728ff1`, checked in the
  Dockerfile) and Alpine 3.20 `build-base` (installed and removed in the same layer; the resolved package list was not
  logged).
* Nothing else. Every later image build used the layer cache (`ST_TEST_DOCKER_OFFLINE=1`); `securet-keepalive` was
  recreated from the local `alpine:3.20` image with `--pull never`.

### Open items

1. **T8 over Telnet** (fixed cost 148-182 ms in Debug against 150 ms; 137 ms in Release). The extra time is three waits of 42-44 ms for small packets
   from busybox telnetd (Nagle against the Docker proxy's 40 ms delayed ACK; our socket already sets TCP_NODELAY). Not
   fixable in the client; to be measured against a telnetd that sets TCP_NODELAY.
2. **Transfer throughput varies 1.5x between runs** on this machine (Defender real-time scanning of received files,
   Docker Desktop on the same cores). A dedicated benchmark host would give stable numbers.
3. **lrzsz X/YMODEM end handshake** (XFAIL); a second X/YMODEM implementation for interoperability tests would close it.
4. **Serial hardware, TTYPE with a real server, Explorer drop**: the manual checks above.
5. **Defender ML false positive** on `test_macro_ui.exe` (`Trojan:Win64/MeduzaStealer.BSA!MTB`). Signed builds (Phase 11)
   and a false-positive submission are the lasting fix; the build directory is currently excluded by the user.
6. **Docker Desktop stability**: the engine stopped answering twice during long runs (2026-12-07 and 2026-12-09); the
   fixture now removes orphaned containers, but a hung engine still fails the Docker suites until it is restarted.
7. Recording does not capture pauses or the output it saw; a recorded macro has no wait steps until the user adds them
   in the review.

### Proposed Phase 11

1. **Application identity**: application icon (window, task bar, installer, file associations), a Windows version
   resource (product name, version, copyright) generated from one version number in CMake.
2. **Global options dialog**: one place for the settings that are now spread over menus and settings.ini (startup
   behaviour, default shell and profile, ZMODEM auto-detection, button bar, logging defaults, Docker-free diagnostics),
   validated and applied without a restart where possible.
3. **About dialog**: version, build, Qt / libssh / SQLite versions and their licences, data and log locations.
4. **Installer**: MSI (WiX) or MSIX with per-user install, Start menu entry, uninstall that leaves user data unless asked,
   windeployqt output and the libssh DLL, upgrade in place.
5. **CI**: a pipeline that builds Debug, Release, werror and ASan, runs the suite (Docker jobs on a Linux runner or a
   Windows runner with Docker), the fuzz replays and a time-boxed fuzz campaign, and keeps test logs as artifacts.
6. **Signed release build**: Authenticode signing of the executable, DLLs and installer, a reproducible Release
   configuration, SBOM and dependency hashes; also the lasting answer to open item 5. *(Signing withdrawn in Phase 13:
   the owner decided that SecureTerminal releases are not code-signed; see SECURITY.md.)*
7. **User documentation**: a user guide (sessions, SSH, SFTP, forwarding, Telnet/serial, transfers, macros, shortcuts),
   a security notes page for administrators, and release notes.
