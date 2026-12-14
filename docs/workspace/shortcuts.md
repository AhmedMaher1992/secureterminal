# Shortcuts

Defined once in `src/ui/ShortcutRegistry.cpp` and bound to `QAction`s by `MainWindow`; terminal views contain no shortcut
logic except their own copy/paste/scroll chords. The terminal view asks the registry during `ShortcutOverride`
(`isApplicationChord`): application chords go to the window's actions, **everything else is delivered to the terminal**.

| Category | Action | Shortcut |
|---|---|---|
| Application | New tab (default shell) | Ctrl+Shift+T |
| | Close tab | Ctrl+Shift+W |
| | Close tab, **only when its session has ended** | Ctrl+W |
| | Next / previous tab | Ctrl+Tab / Ctrl+Shift+Tab |
| | Move tab left / right | Ctrl+Shift+PgUp / Ctrl+Shift+PgDn |
| | Select tab 1-9 | Ctrl+Shift+1 … 9 |
| | Split horizontally (new pane below) | Ctrl+Shift+H |
| | Split vertically (new pane right) | Ctrl+Shift+D |
| | Close pane | Ctrl+Shift+X |
| | Focus next / previous pane | F6 / Shift+F6 |
| | Reopen closed tab, Rename tab | menu / double-click tab |
| | New window, close window | Ctrl+Shift+N, Alt+F4 |
| | Full screen | Shift+F11 |
| Session | Clone to new tab | Ctrl+Shift+K |
| | Quick Connect | Ctrl+Shift+Q |
| | Reconnect | Ctrl+Shift+R |
| Terminal | Copy / Paste / Select all | Ctrl+Shift+C / V / A (handled by the view) |

Deliberately **not** taken: every plain Ctrl+letter (Ctrl+C, D, Z, L, R, A, E, W while live …), Alt+letter, F1-F5 and
F7-F12, arrows, Tab, Esc. A unit test (`shortcutsDoNotCollideWithTerminalKeys`) fails if a registered chord collides with
the reserved list, and another checks that Ctrl+C/D/Z/L are not application chords. F6 is used for pane switching because
very few terminal programs use it; it can be changed in one place.
Ctrl+W is a readline "delete word"/vim window prefix, so it is an application chord only after the session ended.
Ctrl+Tab is registered as an application chord and recognised by the view's ShortcutOverride test (unit-tested at that level). Delivery of real Ctrl+Tab key presses through the Windows input stack was not tested interactively.
# Additional productivity shortcuts

Ctrl+F opens the terminal search bar. Ctrl+V and Shift+Insert paste; multi-line paste confirmation defaults to enabled and can be dismissed permanently with **Don't ask again**. Ctrl+C copies only when a selection is active; without a selection it remains terminal input. See [../productivity/shortcuts.md](../productivity/shortcuts.md) for the existing registry and customization limits.
