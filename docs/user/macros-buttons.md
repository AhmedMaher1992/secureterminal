# Macros and the button bar

A macro is a list of steps: send text, send a key, wait for text (or a regular expression), pause, send the session's
saved password, stop. It types exactly what you could type yourself; it cannot run programs on your computer.

## Recording

1. **Terminal > Macros > Macros: Start Recording** (a red bar appears above the pane).
2. Type as usual. Answers you type at a password or code prompt are **not** recorded (from the prompt until you press
   Enter, Ctrl+C or Ctrl+D), even if the server echoes asterisks.
3. **Terminal > Macros > Macros: Stop Recording and Review...** shows every recorded step. Add *Wait for* steps where the
   macro must wait for a prompt, and a *Send saved password* step right after the wait for the password prompt (it must
   directly follow a wait step). Nothing is saved until you choose *Save*.

## Editing and running

* **Terminal > Macros > Macros: Manage Macros and Buttons...** creates and edits macros and buttons. The editor explains
  problems as you edit.
* Run a macro from the command palette (<kbd>Ctrl+Shift+P</kbd>, type `Macro:`) or from a button. It runs in the active
  pane only; a bar above the pane shows the current step and a *Cancel* button
  (also **Terminal > Macros > Macros: Cancel the Running Macro**).
* *Run on Several Panes...* (right-click a button, or the palette) asks which panes, with the active one checked; with
  more than one it shows the broadcast warning first.
* A wait step stops the macro when its time runs out. A regular expression that is too slow for a flood of output
  stops the macro with a message instead of slowing the terminal; a plain text wait always keeps up.
* A *Send saved password* step over Telnet or raw TCP asks first (the password would cross the network unencrypted).

## The button bar

**Terminal > Macros > View: Button Bar** shows or hides it (also in **Tools > Options...**). Global buttons come first,
then the buttons of the active pane's saved session. A button runs a macro or sends a fixed text. Right-click a button to
edit, delete or run it on several panes; "+" adds one. Buttons are kept in folders, and every folder can be a bar of its own:
see [Commands](commands.md).
