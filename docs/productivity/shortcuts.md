# Keyboard shortcuts

Application shortcuts are defined in `ShortcutRegistry` (`src/ui/ShortcutRegistry.*`). Every action has a stable key
(`tab.new`, `pane.split-vertical`, `terminal.copy`, ...) that never changes with the menu text or the language.

## Customising

**Edit → Keyboard Shortcuts...** opens the editor: a filterable list of every action with its category and current key.
Select an action and press the new key combination; **Remove Shortcut** unbinds it, **Reset** restores its default and
**Reset All** restores every default. Customised bindings are shown in bold. Changes apply when the dialog is accepted.

The editor refuses, with an explanation:

| Refused | Why |
|---|---|
| `reservedTerminalKeys()`: plain Ctrl+letter (except Ctrl+F), Alt+letter, F1-F12 (except F6), Tab, Esc, arrows, Home/End, PgUp/PgDn, Delete, Backspace | shells, editors and full-screen programs use them |
| Keys that type text: any key without Ctrl/Alt/Meta except F-keys (letters, Shift+letter, Return, Space, Insert ...), and Ctrl+Alt+printable (AltGr on many layouts) | they would steal typed input |
| A key already bound to another action | conflict; the message names the other action |
| Multi-key sequences ("Ctrl+K, Ctrl+S") | only single chords are supported |

The one grandfathered exception is the default Ctrl+W of "Close Tab (ended session)": it closes the tab only once the
session has ended and is terminal input while the session lives. No other action can take Ctrl+W.

Copy, Paste, Select All and Find are rebindable like everything else; the terminal view consults the same bindings.
These conventions are fixed and always work: Ctrl+C with a selection copies (without one it is the interrupt),
Ctrl+Insert copies, Ctrl+V and Shift+Insert paste.

## Persistence

Only actions that differ from their defaults are written, to the `[shortcuts]` section of `settings.ini`
(`<action key>=<portable key text>`, several keys separated by `; `, an empty value means "explicitly unbound").
On start-up the file is validated with the same rules as the editor: unknown actions, unreadable keys and entries that
would be reserved, text-producing or conflicting are ignored (the action keeps its default) and logged as warnings, so a
hand-edited file cannot take keys away from the terminal. Swapping two bindings in the file works.

## Command palette

Ctrl+Shift+P opens a palette of the application's *currently enabled* actions, sorted by name. Typing filters
case-insensitively; every space-separated word must appear (in any order, so "tab close" finds "Close Tab"). Up/Down
move the selection, Enter or a double-click runs it. The palette closes before the action runs, and an action that
became disabled while the palette was open is not run. It only triggers existing application actions; it never
executes shell commands or sends text to a terminal.

Tests: `test_shortcuts` (model, persistence through `settings.ini`, conflicts, reserved keys, hand-edited settings,
swaps, the editor dialog, the view honouring rebound Copy/Find) and `test_palette_findbar` (palette filtering, enabled
actions only, keyboard invocation, actions disabled meanwhile).
