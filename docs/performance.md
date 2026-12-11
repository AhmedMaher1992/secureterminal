# Performance

All numbers come from `tests/performance/bench_terminal.cpp` (Release build, MSVC 14.44, Qt 6.8.3),
measured on a Windows 11 laptop (Intel Core i7-1260P, 16 threads). They are single runs on a
non-isolated machine and are meant to show orders of magnitude and scaling, not to be exact.

```
cmake --build --preset release
build\tests\performance\Release\bench_terminal.exe            # full run (about 1 minute)
build\tests\performance\Release\bench_terminal.exe --quick    # reduced sizes
build\tests\performance\Release\bench_terminal.exe --only=BC  # selected scenarios
```

Measurement notes: parsing and state updates are single-threaded, so wall time equals CPU time (the
benchmark reports ~100% CPU for them). Windows' process-time counters under-report on this machine (a 3 s
busy loop read as 0.06 s), so CPU use is derived from the thread cycle counter, calibrated against a spin loop.
Rendering goes through `PainterRenderer` into an offscreen `QImage` (software raster); it does not include
window-system compositing, so real frame rates will be somewhat lower.

## Results

### A. Normal output (`$ echo hello` round trip, 80x24)

0.67 us per command (500,000 iterations in 0.34 s).

### B. High-frequency output (2,000,000 plain lines, 80x24)

| Read size | Time | Throughput | Lines/s |
|---|---|---|---|
| 4 KB | 1.13 s | 130 MB/s | 1.77 M |
| 64 KB | 1.13 s | 130 MB/s | 1.77 M |

The parser is faster than a 1 Gbit/s link (about 125 MB/s). Chunk size does not matter.

### C. Large output with a 1,000,000-line scrollback (4,000,000 lines fed)

| Lines fed | Elapsed | M lines/s (interval) | History lines | History memory |
|---|---|---|---|---|
| 250,000 | 0.13 s | 1.88 | 249,977 | 20 MB |
| 500,000 | 0.32 s | 1.34 | 499,977 | 40 MB |
| 1,000,000 | 0.64 s | 1.56 | 999,977 | 80 MB |
| 2,000,000 | 1.22 s | 1.73 | 1,000,000 | 80 MB |
| 4,000,000 | 2.28 s | 1.88 | 1,000,000 | 80 MB |

* Throughput is flat as history grows and once eviction begins, so scrolling is not quadratic.
* Steady state: 84 bytes per history line; process working set grew by 93 MB (peak 155 MB) for 4,000,000 lines.
  The memory is allocated as lines arrive, not up front.
* Reading history: all 1,000,000 lines decode sequentially in 0.26 s; a random 40-row view of history costs
  about 12 us, far below one frame.

### D. ANSI-heavy output (105 MB of colors, 256/TrueColor, cursor movement, erase, progress bars, CJK/Arabic/emoji)

1.02 s, 103 MB/s.

### E. Full-screen application rewriting every cell every frame (worst case for vim/htop-like programs)

| Size | Bytes/frame | Parse | Software render (full repaint) | Parse + render frames/s | Render of one changed row |
|---|---|---|---|---|---|
| 80x24 | 2.3 KB | 8.3 us | 1.29 ms | 768 | 58 us |
| 120x40 | 5.5 KB | 19.8 us | 3.30 ms | 301 | 81 us |
| 200x60 | 13.0 KB | 48.6 us | 8.65 ms | 115 | 132 us |

State updates are negligible; rendering dominates. In practice only changed rows repaint (the engine marks
them; `TerminalView` invalidates only those), so typical frames cost tens of microseconds. A GPU renderer is
not justified by these numbers; the renderer interface keeps that option open.

### F. History representation: naive `Cell` rows vs packed (300,000 lines of 80 columns)

| Design | Resident memory | Per line | Time |
|---|---|---|---|
| naive `vector<Cell>` per line | 385 MB | 1,346 B | 0.19 s |
| packed UTF-8 + style runs | 29 MB | 101 B (87 accounted) | 0.11 s |

Extrapolated to 1,000,000 lines: ~1.2 GB vs ~88 MB. This is why history is packed (see terminal-engine.md).

### G. Resize with a full 200x60 screen and 100,000 lines of history

110 us per resize (reflow of the visible screen; history is not reflowed).

### Responsiveness in the application

`securet.exe --large-output 1000000` generates 1,000,000 lines through `TerminalSession`. The session parses at
most 8 ms of data per event-loop turn, so the window kept painting and the status bar kept updating while it
worked (observed: "parsing: 134 KB queued, generating 716000/1000000"; all 999,969 history lines present at the
end). `test_session` verifies that large input is parsed in many slices rather than one blocking call.

## Optimization log (measured)

* `Scrollback::push` originally built a `std::string` per cell. Adding an ASCII fast path raised plain-output
  throughput from 48 MB/s to 121-130 MB/s (and made packed history faster to append than naive rows).
* No other optimization has been applied; the numbers above are what the straightforward design delivers.

## Correctness tooling

* Unit tests: 20 CTest tests: the 4 from Phase 0, 14 unit tests for the engine and the Qt layers, a benchmark
  smoke test and a fuzz-replay test.
* AddressSanitizer (`cmake --preset asan`, MSVC `/fsanitize=address`, Release): the engine, session, key-mapper,
  renderer and fuzz tests ran clean. MSVC's ASan has no leak detector, so leaks are covered by
  `test_scrollback::noMemoryGrowthAcrossRepeatedFillAndDestroy` (private memory must not grow across
  repeated fill/destroy cycles) and by the flat working set in scenario C.
* UBSan is not available with MSVC. `ST_ENABLE_UBSAN` works with GCC/Clang.

## Phase 9: line-feed cost and adaptive parsing (2026-12-07)

The ring-buffer screen and the allocation-free history push changed the cost of a line feed. Same machine, Release
`bench_terminal`, baseline (commit d70397e) and Phase 9 run back to back:

| Scenario | Baseline | Phase 9 |
|---|---|---|
| A. `echo hello` round trip | 0.52 us | 0.33 us |
| B. 2,000,000 lines, 4 KB / 64 KB reads | 165.7 / 171.3 MB/s | 219.7 / 231.0 MB/s |
| C. 4,000,000 lines into 1,000,000-line history | 1.69 s (2.41 M lines/s) | 1.33 s (3.11 M lines/s) |
| C. decode all history / random 40-row view | 0.22 s / 9.2 us | 0.20 s / 8.6 us |
| D. ANSI-heavy | 130.1 MB/s | 136.8 MB/s |
| E. full repaint 80x24 / 120x40 / 200x60 (frames/s) | 871 / 343 / 149 | 897 / 386 / 151 |
| G. resize with 100k history | 77.9 us | 62.1 us |

A small engine-only probe (64 KB pieces of `y\r\n`, 80x24) shows where Debug builds spent their time: 180 KB/s with a
200,000-line history and 252 KB/s without before; 2,332 KB/s and 3,886 KB/s after (Release: 14.2 -> 22.8 MB/s with
history).

`bench_productivity` scenario B (simultaneous terminals) varied a lot on this machine during the measurement, so the
two builds were run alternately three times (`--only=B`):

| Build | 10 terminals: MB/s, worst gap | 50 terminals: MB/s, worst gap |
|---|---|---|
| Baseline | 61.5 / 60.7 / 22.7 MB/s; 11.1 / 16.5 / 69.4 ms | 50.1 / 61.7 / 32.7 MB/s; 158.9 / 54.0 / 126.5 ms |
| Phase 9 | 75.6 / 74.8 / 24.2 MB/s; 7.2 / 11.5 / 47.8 ms | 78.6 / 111.2 / 57.6 MB/s; 111.3 / 30.0 / 100.7 ms |

No regression; throughput is higher in every pair. The 100 ms worst-gap target of scenario B is missed by both builds in
some runs on this machine (baseline up to 159 ms, Phase 9 up to 111 ms); in the first, quieter runs both met it (58.0
and 82.2 ms). Full reports: `build/bench-baseline/` and `build/bench-after/` (not checked in).
