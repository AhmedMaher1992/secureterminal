# Terminal engine

Source: [src/terminal/core/](../src/terminal/core). Namespace `st::term`. Pure C++20; the only dependency is
the standard library. Single-threaded and deterministic: all calls come from one thread.

## Components

| Component | File | Role |
|---|---|---|
| `Parser` | Parser.h/.cpp | VT500 state machine (Ground, Escape, EscapeIntermediate, CsiEntry/Param/Intermediate/Ignore, OscString, DcsString, SosPmApcString) plus a streaming UTF-8 decoder. Emits events to a `ParserSink`. |
| `Terminal` | Terminal*.cpp | The `ParserSink`: modes, cursor, pen, charsets, tab stops, scroll regions, alternate screen, device replies, resize/reflow. Also implements `LineSource`. |
| `Screen` | Screen.h/.cpp | Grid of `Row`s (each a `std::vector<Cell>`, a soft-wrap flag and a dirty flag) with the scroll region. The grid is a ring (Phase 9): a whole-screen scroll moves the base index instead of rotating rows; partial scroll regions normalise the ring and rotate. |
| `Scrollback` | Scrollback.h/.cpp | Packed history in a chunked arena. |
| `Cell` | Cell.h | 16-byte cell. |
| `Selection` | Selection.h/.cpp | Character/word/line/rectangular selection over stable line ids, and text extraction. |
| `Input` | Input.h/.cpp | `encodeKey`, `encodePaste`, `encodeFocus`, `encodeMouse`: pure functions of event + modes. |
| `Unicode` | Unicode.h/.cpp | `charWidth`, UTF-8 encoding, `ClusterTable`. |
| `Modes` | Modes.h | Table-driven terminal modes. |
| `TerminalHarness` | Harness.h/.cpp | Scripted feeding and text inspection for tests, benchmarks and the demo menu. |

## Cell format

```
struct Cell { char32_t cp; uint32_t fg; uint32_t bg; uint16_t attrs; uint16_t reserved; };   // 16 bytes
```

* `fg`/`bg`: top byte = kind (default / indexed / RGB), low 24 bits = payload. 256-color and TrueColor need no
  side tables and nothing is allocated per cell.
* `attrs`: bold, dim, italic, underline, strike, inverse, blink, hidden, plus structural flags `Wide`,
  `Continuation` (second cell of a 2-column character) and `Spacer` (filler when a wide character wraps).
* `cp` is 0 (empty), a code point, or has the top bit set and indexes the `ClusterTable`, which interns
  "base + combining marks" sequences (max 8 code points, 65,536 entries, then extra marks are dropped).
  Cells therefore stay self-contained: scrolling, insert and delete never have to move side data.

### Why 16 bytes, and why history is packed

Two designs were considered and measured (benchmark F in [performance.md](performance.md)):

1. Store everything as `Cell` rows: simple, but 80 columns x 16 B = 1,280 B per line, i.e. ~1.2 GB for the
   1,000,000-line target (measured: 1,346 B/line resident).
2. A smaller live cell (8 B with an interned style id) would halve that, but needs a style table with
   reference counting or garbage collection, and still costs ~640 B/line.

The live screen is tiny (80x24x16 B = 30 KB), so its cell size is irrelevant to memory; direct
colors keep the hot path simple. Memory only matters for history, so history uses its own format: UTF-8
text plus sparse style runs, trailing blanks trimmed, in 256 KB chunks (128 KiB since Phase 13). Measured: **84 B per line**
(15x smaller than design 1), 80 MB for 1,000,000 lines, with push throughput higher than design 1.

Packed line layout: `u16 cells | u16 textBytes | u16 runs | u8 flags | u8 pad | text | runs[12 B each]`.
A line in the default style stores no runs. Lines live back to back in chunks; eviction frees whole chunks
as they empty (one spare chunk is kept to avoid allocator churn). Appending is O(line length), reading a line
by index is O(1) plus decode (~0.25 us), and there is no per-line heap allocation.

**Phase 13 (history memory).** Measured with `bench_terminal --only=I` (Release, one fill per process, a full default
history of 100,000 lines after 300,000 pushes): rc2 cost 121.2-121.9 bytes per 80-column ASCII line and 41.0-41.9 per
empty line, of which 28-30 bytes were the line index, a `std::deque<LineRef>` (MSVC allocates one heap block per two
8-byte elements plus a map entry). The index is now a ring of fixed blocks of 4,094 `LineRef`s (32,752 bytes: with the
Windows heap's 16-byte header exactly 32 KiB, which the heap stores without overhead; 8 KiB and 16 KiB blocks cost 36 %
more, measured), recycled through one spare block; a history with a smaller limit uses blocks of limit + 1 lines. Text
chunks are 128 KiB less 16 bytes (a 256 KiB request cost 2 % more; the spare chunk now costs 1.3 instead of 2.6 bytes per
line; the widest line the engine holds, 4,096 columns with a style and a link on every cell, is about 81 KB). After:
99.0-99.3 bytes per ASCII line, 18.8 per empty line, index 8.3-8.9 measured (8.5 accounted). Scrolling, history decode,
resize reflow, search and the flood benchmark are not slower (interleaved runs; numbers in docs/phase13-report.md).

## Stable line ids

`LineSource` exposes lines by id. `id = evicted + index`, which does not change as output scrolls into history
or old lines are evicted. Selections and the view store ids, so they follow their text. Valid ids are
`[firstLine(), endLine())`; the alternate screen reports ids `0..rows-1` with no history.

## Wide characters, combining marks, bidi

* `charWidth` returns 0, 1 or 2 from compact range tables (East Asian Wide/Fullwidth, emoji presentation,
  combining marks and format characters). It is a pragmatic subset of Unicode 15, not a generated full table.
* A width-2 character occupies two cells; the second is `Continuation`. Overwriting, erasing, inserting or
  deleting half of a pair blanks the other half, so `Wide` is always followed by `Continuation`
  (checked by invariants in the fuzz tests). A wide character that does not fit in the last column leaves a
  `Spacer`, marks the row wrapped and goes to the next row.
* Zero-width code points attach to the previous cell through the `ClusterTable`. A combining mark at the start
  of a line, with nothing before it, is dropped.
* Not implemented: grapheme-cluster segmentation beyond zero-width joining (so ZWJ emoji sequences occupy
  multiple cells), variation-selector width changes, bidirectional reordering and Arabic contextual shaping
  across cells. Arabic text renders cell by cell in logical order.

## Resize and reflow

`Terminal::resize` reflows the **visible primary screen**: soft-wrapped rows are joined into logical lines,
re-wrapped at the new width, and the cursor is tracked through the transformation. Rows that no longer fit
move into history (never the cursor's row); extra rows pull lines back out of history when the height grows.
History is stored packed and is not reflowed (it keeps its original wrapping). The alternate screen is
truncated/padded, like xterm. Sizes are clamped to 1..4096 columns and 1..1024 rows; 1x1 is valid.

## Modes

`Modes.h` has a `Mode` enum and `kModeTable` mapping (number, private) to a mode. `Terminal::setMode` looks the
mode up and calls `onModeChanged` only for modes with side effects. Adding a simple mode is one enumerator and
one table row. Implemented: IRM (4), LNM (20), DECCKM (1), DECSCNM (5), DECOM (6), DECAWM (7), cursor blink
(12), DECTCEM (25), keypad (66 and DECKPAM/DECKPNM), X10 mouse (9), 1000, 1002, 1003, focus (1004), SGR mouse
(1006), alternate screen (47, 1047, 1048, 1049), bracketed paste (2004), synchronized output (2026, state
only). `CSI ? Ps $ p` (DECRQM) reports any of them.

## Supported sequences

* C0: BEL BS HT LF VT FF CR SO SI. ESC: 7 8 D E M H c = > ( ) charset designation, `# 8`.
* CSI cursor: A B C D E F G H I Z ` a d e f s u. Erase: J K X (ED 0-3, EL 0-2). Edit: @ P L M. Scroll: S T,
  DECSTBM `r`. Tabs: HTS, TBC `g`. REP `b`. DECSCUSR `SP q`. DECSTR `! p`.
* SGR: 0-9, 21-29, 30-37, 38 (5;n, 2;r;g;b, and colon forms), 39, 40-47, 48, 49, 90-97, 100-107,
  underline sub-parameters `4:n`.
* Reports: DSR 5/6 (and `?6`), DA1, DA2, DECRQM.
* OSC 0 and 2 set the title (control characters stripped, 1 KB cap). OSC 8 (hyperlinks, Phase 9) is recorded: the cell's
  16-bit `link` field holds an id into a table of at most 4096 printable-ASCII targets (2048 bytes each). Since Phase 10
  history keeps the ids too (sparse link runs, 10 bytes for a line with one link, nothing for lines without), so the
  table is no longer cleared on RIS; ids that no screen cell or history line refers to are reclaimed when it is full;
  the engine never acts on a target, the UI decides ([productivity/highlighting-links.md](productivity/highlighting-links.md)).
  All other OSC commands, including 52 (clipboard), are deliberately ignored.
* DCS, SOS, PM, APC are parsed and discarded (capped). DEC special graphics (line drawing) is supported
  through G0/G1 and SO/SI.
* Only 7-bit C1 forms (ESC + letter) are recognized: bytes 0x80-0x9F are UTF-8 data, not controls.
* Window manipulation (`CSI t`) is ignored by design.

## Robustness limits

CSI parameters: at most 32, values clamped to 65,535. OSC/DCS payloads are capped at 8 KB (oversized
strings are dropped whole). Titles are capped at 1 KB. Cluster table capped at 65,536 entries. Invalid UTF-8
becomes U+FFFD and decoding resumes at the offending byte. The deterministic fuzz tests run thousands of
random and sequence-biased streams (random chunking, random resizes) and check structural invariants after
each; `tests/fuzz/fuzz_parser.cpp` is a libFuzzer entry point over the same code.

## Input encoding

`encodeKey(KeyEvent, InputModes)` implements: printable UTF-8, Ctrl chords (`@`..`_`, letters, space, `?`),
Alt as ESC prefix, Enter (CR or CRLF in LNM), Backspace (DEL; Ctrl+Backspace = BS), Tab/Shift+Tab, cursor
keys (normal `CSI A`, application `SS3 A`, modified `CSI 1;m A`), Home/End, Insert/Delete/PageUp/PageDown
(`CSI n ~`, modified `CSI n;m ~`), F1-F20, application and numeric keypad. `encodePaste` normalizes line
endings to CR, frames text with `ESC[200~ ... ESC[201~` in bracketed mode, and strips any embedded end marker so
pasted text cannot break out of the bracket. `encodeMouse` supports X10, normal, button and any-event
tracking with legacy and SGR encodings.
The Qt-specific translation lives in `ui/terminal/KeyMapper.cpp`, so the widget contains no sequence logic.

## Selection and clipboard text

`Selection` stores `(line id, column)` endpoints and a mode (character, word, line, rectangular); word and
line modes expand at the endpoints (line mode follows soft wraps). `text()` produces clipboard text: soft-wrapped
rows are joined without a newline, blanks beyond a line's content are dropped, interior blanks are kept, wide
characters are emitted once, combining marks are included, rectangular selections trim each row, and the
newline sequence is configurable (`SelectionTextOptions`). The view clears the selection on resize and on
alternate-screen switches.

## Known limitations

* Blinking text is drawn steady (the cursor does blink).
* Box-drawing and block characters come from the font; pixel-perfect procedural drawing is future work.
* History is not reflowed on resize; no sixel/graphics, no OSC 52.
* `charWidth` is a compact table, not generated from the Unicode database.
