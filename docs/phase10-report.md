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
