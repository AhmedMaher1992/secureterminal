# Productivity validation

## Automated tests

| Test | Covers |
|---|---|
| `test_terminal_search` | ANSI-styled ASCII, case and whole-word options, forward/backward and wrap, soft-wrapped Unicode cell positions, visible-screen bounds, no match |
| `test_palette_findbar` | command palette: enabled actions only, sorting, multi-word case-insensitive filtering, Up/Down + Enter invocation, an action disabled while the palette is open is not run; find bar: Ctrl+F opens it and focuses the query, Enter / Shift+Enter / arrows step through matches, case / whole-word / visible-screen options change the result, Escape closes it, removes the highlight and returns focus (typing reaches the terminal again) |
| `test_shortcuts` | shortcut model, `settings.ini` persistence, conflicts, reserved keys, hand-edited settings, swaps, the editor dialog, the view honouring rebound Copy/Find |
| `test_recorder` | raw capture, pause/resume, rotation, overflow, open failure; plain-text transcripts (escapes removed, soft wraps joined, rows logged as finally rendered, alternate screen excluded, timestamps), log file name templates and never-overwrite |
| `test_profiles_ui` | colour schemes and custom palettes, cursor default and bell reaching engine and view, bell rate limit, automatic logging on connect, Profiles dialog round trip |
| `test_migrations`, `test_sessions` | migration 6 (profile assignments survive the table rebuild), new profile fields persist and are validated |

These are offscreen unit and widget tests, not interactive GUI tests. The recorder tests do not simulate sustained disk
saturation or shutdown with a full 8 MiB queue.

The saved-session tree supports persisted favorites and a Recent scope derived from `last_used_at` (the 50 most recently
used saved sessions; no authentication data). Migration 5 added the favorite flag.

## Performance (Phase 8b)

`bench_productivity` (Release) measures the Phase 8 targets. The targets were written into the benchmark before the
first run. Only the search target existed before (250 ms per 100,000 lines, `search.md`), scaled linearly to 1M lines;
the others are this phase's own choice:

| Scenario | Target |
|---|---|
| Search over 1,000,000 retained lines | full scan <= 2.5 s; no single UI batch > 16 ms |
| 10 and 50 simultaneous terminals | worst event-loop gap <= 100 ms while all stream; idle CPU < 1 % |
| Logging at 10 and 50 MB/s | recorder never fails, raw file size == bytes received, gap <= 100 ms, and the terminal keeps parsing at >= 95 % of the offered rate (logging must never slow it down; this last condition was added after the first dry run made the gap visible, it only tightens the target) |
| Broadcast to 10 panes | keystroke delivered to all 10 transports <= 16 ms (p99) |
| Worst GUI event-loop gap | <= 100 ms in every scenario |

Conditions: 2026-12-06, Windows 11 x64, MSVC 14.44 Release, Qt 6.8.3, `QT_QPA_PLATFORM=offscreen` (widgets are laid out
and painted into the offscreen backing store; real window compositing is not included), synthetic output (log-like
coloured lines of ~90 bytes) fed directly into `TerminalSession` the way a transport does, honouring flow control. One
run each. The event-loop gap is the longest interval in which a 1 ms precise timer on the GUI thread was not serviced.

### Results

| Scenario | Result | Target |
|---|---|---|
| Search, 1,000,000 lines, match on the last line | 1162 ms, 3907 batches of 256 lines, worst batch 0.57 ms | met |
| Search, 1,000,000 lines, no match (full scan): case-insensitive / case-sensitive / whole word | 1152 / 1168 / 1276 ms, worst batch 0.56 / 0.78 / 1.37 ms | met |
| Same search through the find bar (one batch per event-loop turn, painting in between) | 1448 ms until highlighted, worst gap 3.2 ms | met |
| 10 terminals streaming, 400x250 px each | 63.3 MB/s parsed in total (6.3 MB/s each), worst gap 13.8 ms, idle CPU 0.00 %, 6.8 MiB working set per terminal | met |
| 50 terminals streaming, 200x150 px each | 64.2 MB/s in total (1.3 MB/s each), worst gap 43.9 ms, idle CPU 0.00 %, 5.3 MiB per terminal (287 MiB total) | met |
| Raw logging at 10 / 50 MB/s | parsed 10.0 / 50.0 MB/s, file == received (60 / 300 MB), max backlog 204 / 1216 KB, worst gap 5.9 / 11.0 ms | met |
| Plain-text logging with timestamps at 10 / 50 MB/s | parsed 10.0 / 50.0 MB/s, recorder kept recording, max backlog 204 / 1280 KB, worst gap 9.1 / 11.0 ms | met |
| Broadcast to 10 panes | delivered to all transports: median 0.004 ms, p99 0.039 ms, max 0.062 ms; until all 10 terminals parsed the echo: median 1.6 ms, p99 7.9 ms | met |
| Worst GUI event-loop gap across B, C, D and the find bar | 43.9 ms (50 streaming terminals) | met |

The aggregate parse rate is the GUI thread's limit for this kind of output with painting (all terminals share one
thread, see threading.md); more terminals divide it rather than add to it.

### Misses found and fixed in this phase

The first (quick, 100,000-line) dry run missed two targets. Both were fixed in the product, not in the benchmark:

* **Search:** 1027 ms for 100,000 lines (target 250 ms; about 10 s for 1M by extrapolation). `makeRow` allocated a
  `std::string`, a `QString` and a case-folded copy for every cell. An allocation-free ASCII path and reused buffers
  brought 1M lines to 1.16 s (about 9x faster); non-ASCII cells still use full Unicode case folding.
* **Plain-text logging:** at 50 MB/s offered, the terminal parsed only 11.0 MB/s (backlog grew to 78 MB) because every
  logged line formatted a `QDateTime`. The stamp is now formatted once per millisecond and ASCII cells are appended
  directly; the terminal keeps up at 50 MB/s.

The dry run also exposed two harness errors that were corrected before the measured run: "idle CPU" read 93-100 %
because the harness busy-polled `processEvents` (it now blocks in a real event loop), and the broadcast echo probe timed
out when a narrow pane's cursor was on its last column (it now waits for each session's `updated()`).

Not measured here: real window compositing at 4K/high DPI, real SSH/ConPTY transports in these scenarios (their own
benchmarks are in performance.md, ssh/performance.md and windows/conpty.md), and sustained disk saturation.

Run: `build\tests\performance\Release\bench_productivity.exe [--only=ABCD] [--quick]` with
`QT_QPA_PLATFORM=offscreen`; it prints the tables and writes `bench_productivity.md` in the current directory.

## Phase 8b verification record (2026-12-06)

| Check | Command | Result |
|---|---|---|
| Debug build + full suite (Docker running) | `cmake --build --preset debug`, `ctest --preset debug -j6` | 0 warnings; 54/54 passed; skips: `test_localshell` realVimWhenAvailable (Git for Windows vim not installed) and pwshWhenInstalled (pwsh not installed) |
| Release build + full suite | `cmake --build --preset release`, `ctest --preset release -j6` | 0 warnings; 54/54 passed; same two skips |
| Warnings as errors | `cmake --preset werror`, `cmake --build --preset werror` and `--preset werror-release` | both configurations build with `/WX` |
| AddressSanitizer, the 18 suites touched in Phase 8b | `cmake --preset asan`, `ctest --preset asan -R ...` | 17/18 passed, no AddressSanitizer report. `test_ssh_realworld` failed one case on time only: `yesFloodIsThrottledAndTerminatedPromptly` did not get the shell's answer within its 120 s bound, because the instrumented Debug engine drains the already-received flood even more slowly than plain Debug (worst event-loop gap 2551 ms, see "Debug-build flood latency" in decisions.md). The other 15 real-world cases passed under ASan. |

The 54 CTest entries are 50 QtTest suites, `bench_terminal_smoke`, `fuzz_parser_replay` and the two skip-summary
fixtures.
