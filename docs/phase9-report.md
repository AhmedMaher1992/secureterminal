# Phase 9 report: connection features (2026-12-07)

Windows 11 (build 26300), MSVC 14.44, Qt 6.8.3, libssh 0.11.1 + mbedTLS 3.6.2, Docker Desktop 25.0.3 with the
Alpine 3.20 OpenSSH 9.7 test image. Every number below comes from a command run in this phase; the raw outputs are in
`build/` (not checked in): `final-debug2.txt`, `final-release2.txt`, `final-asan.txt`, `final-werror-*.txt`,
`bench-baseline/`, `bench-after/`.

## What was done

| Part | Commit | Content |
|---|---|---|
| 1 | ca6fc18 | Adaptive parse step and time-based flow-control high-water mark; ring-buffer screen and allocation-free history push (risk 8 resolved); two-hop real OpenSSH ProxyJump test (three containers); Limitations sections of the SSH and SFTP docs brought up to date |
| 2 | 21678a1 | Automatic reconnect (off / ask / automatic, backoff with jitter, attempt cap, countdown bar with Reconnect now / Cancel) for terminal panes (in place, through the connect queue), SFTP browsers and forwarding; never after authentication, host-key, cancel or configuration failures; schema v7 |
| 3 | 6428077 | Windows OpenSSH agent pipe and Pageant through an in-process bridge (decision in decisions.md and [ssh/agent.md](ssh/agent.md)); request filter (list and sign only); agent forwarding as an opt-in with warning and indicator; `loopbackPair()` hardened; schema v8 |
| 4 | 9e14c84 | SSH environment variables and startup command; logon actions (expect/send, saved-secret references, never broadcast, first timeout stops, cancel); keyword highlighting per profile with validation and a runtime guard; http/https and OSC 8 links on Ctrl+click after confirmation; schema v9 |
| 5 | 3eff94d | SFTP drag-and-drop with Explorer; resume from a verified offset; session export/import (versioned JSON, preview, no overwrite, no secrets); hashed `known_hosts` matching |
| 6 | (this commit) | Verification, two fixes found by it (countdown tick, test data under ASan), docs and this report |

Security reviews: agent forwarding in [ssh/agent.md](ssh/agent.md), logon actions in [sessions/logon.md](sessions/logon.md),
links in [productivity/highlighting-links.md](productivity/highlighting-links.md), import in
[sessions/portability.md](sessions/portability.md).

## Test totals

| Run | CTest entries | QtTest functions | Result |
|---|---|---|---|
| Debug, full suite with Docker (final) | 63/63 passed | 1123 passed, 0 failed, 2 skipped | pass |
| Release, full suite with Docker (final) | 62/63 passed | 1122 passed, 1 failed, 2 skipped | `test_reconnect::barShowsCountdownAndDrivesTheScheduler` failed: a real bug (below), fixed, then 10/10 Release runs passed |
| ASan (Debug), full suite with Docker | 62/63 passed | 1122 passed, 1 failed, 2 skipped | `test_highlight::aRuleTooSlowOnRealOutputIsSwitchedOff` failed (below); after the change `test_highlight`, `test_reconnect` and `test_reconnect_docker` passed under ASan, Debug and Release |
| Debug, full suite (earlier final run) | 62/63 | - | `test_recorder` failed once (no log captured: QtTest output is not visible to this harness); not reproduced in 20 serial runs and 40 runs under 8x parallel load. Open item |
| werror Debug and Release builds | - | - | both built with no warnings |

Skipped (both builds, every run): `test_localshell::realVimWhenAvailable` (Git for Windows vim.exe not installed) and
`test_localshell::pwshWhenInstalled` (PowerShell 7 not installed). No suite was skipped as a whole; every Docker suite ran.

Fixes found by the final verification, made in the product:

* **Countdown could skip a number.** The reconnect countdown ticked on a coarse 1 s timer, which may fire early; the bar
  then went from "5 s" to "3 s". The tick is now a precise 250 ms timer.
* **Pattern budget under load.** A wall-clock budget check could reject a cheap literal pattern when the machine was busy
  (suspected cause of one unexplained `test_portability` exception in a Release run; not reproduced afterwards). Each
  sample row is now timed three times after a warm-up and the fastest run counts; 0 failures in 40 parallel runs.

One test change: under ASan the benign comparison rule of the highlighting guard test ("aaa" on 40 rows of `a`, 8000
cell overrides) also exceeded the 8 ms guard and was correctly switched off; the benign rule is now one that matches once
per row. The guard itself is unchanged.

## Measured numbers against targets

| Target | Measured | Result |
|---|---|---|
| `yesFloodIsThrottledAndTerminatedPromptly` passes under ASan | Ctrl+C answered after 3638 ms (was more than 120 s), worst gap 31 ms (was 2551 ms) | met |
| Worst GUI gap in Debug during the `yes` flood <= 100 ms | 30 ms (was 545 ms); Ctrl+C answered after 2454 ms (was 50.7 s) | met |
| No Release regression in `bench_terminal` | all scenarios equal or faster, e.g. plain output 171 -> 231 MB/s (final run 236 MB/s), history fill 2.41 -> 3.11 M lines/s, resize 77.9 -> 62.1 us ([performance.md](performance.md)) | met |
| No Release regression in `bench_productivity` | scenario B alternated with the baseline binary: Phase 9 throughput higher in every pair (50 terminals 58-111 vs 33-62 MB/s), worst gaps 30-111 vs 54-159 ms | met (no regression) |
| `bench_productivity` own targets (Phase 8) | final run: worst gap 29.6 ms (<= 100 ms met); search met; logging C "plain text + timestamps at 50 MB/s" **missed once**: the recorder stopped (its 8 MiB queue overflowed, 77.4 MB written) | see below |
| Highlighting: 50 rules add <= 16 ms to a full 200x60 repaint (Release) | 3.12 / 4.08 / 5.38 ms with 0 / 10 / 50 rules (+2.26 ms) | met |
| Reconnect storm of 10 panes stays within the connect queue | at most 4 attempts in flight (limit 4), 6 queued, all back 251-352 ms after sshd listened | met |
| Resume continues from the verified offset | upload resumed at 29,120 KiB of 98,304 KiB; download at 33,152 KiB; sha256 equal; changed source and damaged partial restart | met |

The logging miss: in the final full `bench_productivity` run the plain-text-with-timestamps recording at 50 MB/s
stopped because the disk did not drain the 8 MiB recorder queue fast enough; four further runs alternating the baseline
binary and the Phase 9 binary all met it (both builds), and the baseline binary itself missed this case once earlier in
this phase. The recorder behaves as designed (it fails visibly instead of slowing the terminal), but the target is
disk-dependent on this machine; it is listed as open below.

## Open items

* `test_recorder` failed once in a full Debug run without a captured log; not reproduced since (60 runs).
* Logging at 50 MB/s with timestamps can overflow the recorder queue on this disk (Phase 8 target, missed 1 of 5 runs).
* Neither the real Windows OpenSSH agent service nor Pageant was available; both paths are tested against fakes (a
  scripted pipe agent and a fake Pageant window). The forwarded-agent hop is tested end to end in Docker.
* libssh's client callback for forwarded agent channels needs a server-enabled build; channels are taken from libssh's
  message queue instead. Other queued server requests are dropped unanswered, as before.
* libssh's 2 MB channel window is fixed (`WINDOW_DEFAULT`), so data already in flight after Ctrl+C is bounded by bytes, not
  time (about 1 s in Debug, 3.6 s under ASan).
* Resume covers single-file transfers; directory transfers restart their remaining files.
* Drag to Explorer downloads at drop time and the drop waits for it; very large drags block the drop until done (no
  virtual-file data object).
* OSC 8 targets are not kept in scrollback history.

## Proposed Phase 10 scope

1. **Transport abstraction for non-SSH sessions.** A session-type field beyond Local/SSH, a `TerminalTransport` per
   protocol, editor pages and launcher support, reconnect policy reuse where it makes sense.
2. **Telnet** (RFC 854/855 with NAWS, TTYPE, ECHO, SGA, BINARY negotiation; no automatic credentials in clear text unless
   the user explicitly configures it; test double in Python plus a Docker telnetd).
3. **Serial** (Windows COM ports through overlapped I/O: baud, data bits, parity, stop bits, flow control, DTR/RTS, break;
   device enumeration and hot-unplug; tested with a com0com-style virtual pair if the user approves installing it,
   otherwise a named-pipe loopback double).
4. **X/Y/Zmodem** (send and receive over any transport; ZMODEM auto-detect with a confirmation before writing files;
   crash recovery; strict filename sanitisation reusing the SFTP rules; tests against `lrzsz` in Docker).
5. **Macros and scripting with a button bar.** A small, sandboxed script model (data plus a limited expect/send/wait
   vocabulary building on logon actions; no shell interpolation; credentials by reference only; never broadcast unless
   explicitly targeted), a per-session/global button bar, and a recorder that captures typed input into a macro. A
   security review like Phase 9's for scripts.
6. **Carry-overs:** a larger or disk-aware recorder queue for timestamped plain-text logs; a virtual-file drag source for
   very large SFTP drags; resume for directory transfers.
