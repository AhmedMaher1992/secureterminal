# Accessibility through UI Automation (Phase 13)

Screen readers and other assistive technology on Windows read an application through **UI Automation** (UIA). Qt maps
its accessibility interfaces (`QAccessible`) to UIA providers. This page describes the automated check of that tree, what
it found in 1.0.0-rc2 and what was fixed. It does **not** replace a pass with a screen reader (Narrator or NVDA): the
check proves that names, roles, focus and text are present, not that the result is pleasant to use.

## The check

`st_uia_walk` (`tests/uia/uia_walk.cpp`, test-only) is a UIA client in its own process: it walks the raw UIA tree of one
top-level window (`ElementFromHandle`, `RawViewWalker`) and records every element's control type, name, automation id,
class, keyboard focusability, enabled and offscreen state, rectangle and whether the Text pattern is available. It must
run in a separate process because UIA calls back into the window's GUI thread, which keeps processing messages while
the walk runs. The walker is per-monitor DPI aware so its rectangles are physical pixels.

`st_gallery --uia <report>` (`tests/gallery/gallery_main.cpp`) opens the real main window and every dialog, dock and bar
of the gallery catalogue on the windows platform and runs the walker on each window. It passes the walker the widgets
Qt can give keyboard focus to (visible, enabled, Tab focus, in physical pixels) and, for a window with a terminal, the
first non-blank row of the first terminal. The walker reports:

| Problem | Meaning |
|---|---|
| `no-name` | an interactive control (button, edit, combo box, check box, radio button, list, tree, table, tab item, slider, spinner, menu item, hyperlink, document) on screen with an empty Name |
| `no-role` | a keyboard-focusable element of control type Custom (nothing a reader can announce) |
| `unreachable` | a widget Qt lists as focusable without a focusable UIA element at the same top-left corner and height (and no greater width; Qt reports a check box as wide as its text) |
| `terminal-text` | the terminal's visible text is not exposed through the Text pattern |

Run (windows open on the desktop until it ends):

```bat
set QT_QPA_PLATFORM=windows
build\tests\Debug\st_gallery.exe --out build\uia --theme light --uia build\uia-report.txt
```

## Results (light theme, monitor at 125 %, 43 windows)

| | rc2 (Part 2 code) | rc3 |
|---|---|---|
| Unnamed interactive controls | 56 | 0 |
| Windows whose terminal text no client can read | 8 (every window with a terminal) | 0 |
| Focusable widgets UIA cannot reach | 0 real (24 reports at first, all from how the check matched rectangles; see below) | 0 |
| Focusable elements without a role | 0 | 0 |

Fixed (product defects):

* **The terminal** had no accessibility interface: UIA saw a nameless pane, and the screen's text existed only as
  pixels. `ui/terminal/TerminalAccessible` now exposes it as a read-only, multi-line **Edit** named "Terminal" with
  `QAccessibleTextInterface` (UIA Text pattern): the rows on screen top to bottom (history when scrolled back), the
  cursor position, character rectangles and the offset at a point. Text-changed and cursor-moved events are sent at most
  every 250 ms and only while an accessibility client is active, so a flood costs nothing when no reader runs.
  `test_view::screenTextIsAccessible` checks it.
* **Names**: the Sessions dock's filter field, scope list and session tree; the SFTP browser's path field, file table and
  transfer table; the 20 colour swatches of a custom profile palette (they had only tooltips); the text fields inside the
  editable combo boxes (Profiles font, Quick Connect and session editor serial port and baud rate); the Shortcuts key
  field and the text field inside it.

What the first reports of `unreachable` were: Qt reports a `QCheckBox` as wide as its text while the widget fills its
layout cell (15 reports), a `QSpinBox`'s inner text field is part of its focusable Spinner element (6), and a hidden tab bar
has zero height (1); the matching rule and the list were corrected, and no focusable widget remained without a UIA
element.

## What stays

* No screen reader pass yet (Narrator, NVDA): announcements, reading order and the usefulness of the terminal's text
  events are not verified by a person. This is the remaining accessibility check before 1.0.0.
* The terminal exposes the screen, not the whole history at once (scroll back to read older lines) and no selection
  through the accessibility API; terminal colours and attributes are not reported as text attributes.
* Text-changed events report the whole visible text, not the changed range.
* Only the light theme at the monitor's own scale was walked; names and roles do not depend on theme or scale.
