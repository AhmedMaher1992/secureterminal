# Keyboard shortcuts

Application shortcuts are defined in `ShortcutRegistry`, and terminal-owned chords are routed to the focused terminal. In particular, Ctrl+C with no selection remains terminal input; Ctrl+W remains terminal input while a pane is live. Ctrl+F opens terminal search. Copy and paste use Ctrl+Shift+C / Ctrl+Shift+V by default, while Ctrl+C with a selection and Ctrl+V are supported by the terminal view.

Custom shortcut editing and persistence are not implemented. Do not bind plain Ctrl+letter, Alt+letter, or terminal function-key combinations to global application actions: shells, editors, and full-screen programs rely on them.

Ctrl+Shift+P opens a command palette that filters currently enabled application actions. It invokes existing application actions and does not execute shell commands.
