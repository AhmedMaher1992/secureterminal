# Synchronized input

Use the **Broadcast Input** menu to choose Disabled, Active Pane, Selected Panes, This Window or All Windows. (Until 1.0 there was one window and *This Window* was called *Entire Workspace*; the mode never reaches another window by itself, see [windows](../workspace/windows.md).) The first activation in an app run shows a warning. **Don't ask again** persists a preference to skip future warnings. While active, a red status banner names the mode. The command palette can toggle broadcast between Disabled and This Window.

Keyboard chords and paste text route from `TerminalView` through `WorkspaceController`; mouse reporting and focus events are not broadcast. Input is sent once per eligible target in the current order, and each target applies its own bracketed-paste mode. Disconnected or closed targets are skipped. Selected mode always includes the source pane to avoid typing into a hidden set while the focused pane receives nothing.

Measured delivery to 10 panes (Phase 8b, `bench_productivity`): median 0.004 ms, p99 0.039 ms until every transport has
the keystroke; p99 7.9 ms until all ten terminals have parsed the echo. See [testing.md](testing.md).

## Secret-prompt guard

Before broadcasting, the controller checks the cursor line of the source pane and of every target
(`terminal/SecretPrompt`). If a pane appears to be asking for a secret, the input goes only to the source terminal and
the banner says broadcast is suspended. Since Phase 11 the decision is **sticky per pane**: once a pane was seen at such
a prompt, everything typed or pasted into it counts as secret until **Enter** (CR or LF, also keypad Enter `ESC O M`),
**Ctrl+C** or **Ctrl+D** reached that pane, whatever the server echoes meanwhile (asterisks with sudo's `pwfeedback`,
nothing, or the prompt again). The macro recorder uses the same state (see [sessions/macros.md](../sessions/macros.md)).
A consequence: if a server abandons a prompt without the user answering it, the next line typed into that pane is still
treated as secret (not broadcast, not recorded) until it is ended with Enter; broadcast from other panes stays
suspended while that pane is in this state.

**Recognised** (case ignored, blanks around the text and before the final `:` ignored, only the last 256 characters
examined): a line ending in `:` whose last words are *password*, *passphrase*, *passcode*, *PIN*, *OTP*,
*verification code*, *one-time code*, *one-time password*, *security code*, *authentication code*, *token code*, or
the translations *Passwort*, *Kennwort*, *mot de passe*, *contraseña*, *senha*, *wachtwoord*, *parola*, *hasło*
("Password:", "alice@host's password:", "Retype new password:", "NewPassword:", "Mot de passe :", "PIN:"); and a line
ending in `:` that contains *password for*, *passphrase for* or *PIN for* ("[sudo] password for alice:",
"Enter passphrase for key '...':", "Password for 'https://x@github.com':", "Enter PIN for 'PIV Card':"). *PIN*, *OTP*,
*parola* and *hasło* must be whole words ("spin:" is not a prompt).

**Not recognised**: prompts that do not end with `:` ("Password> ", "Password?", "Enter password"), other wording before
the colon ("Passcode or option (1-3):" from Duo, "Response:", "Enter token:", "Secret:"), languages not listed above,
prompts drawn somewhere other than the cursor line (full-screen dialogs, curses password boxes), and a prompt that the
server already overwrote before the first key was typed. Lines that merely mention a password ("Your password expires
in 3 days.") are not prompts. The list is tested in `test_secret_prompt`.

This is a heuristic and can miss prompts or produce false matches; never rely on it as a secret detector. Broadcast can
send destructive commands to several machines at once. Review the banner and target selection before typing.
