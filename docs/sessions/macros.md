# Macros, recording and the button bar (Phase 10)

A macro is data: a name, a description and an ordered list of steps from a fixed vocabulary. It is stored in the
session database (schema v11), exported and imported with sessions (format 3), and run by one runner per pane. There
are no expressions, variables, loops, conditions, file or process access, and nothing from a macro is ever passed to
a shell other than as text typed into the pane, exactly as the user could type it.

## Steps

| Step | Does | Limits |
|---|---|---|
| Send text | Sends the text as typed (UTF-8), then Enter when chosen | 1-4096 bytes; no control characters except Tab (keys are key steps) |
| Send key | Sends one named key: Enter, Tab, Escape, Backspace, arrows, Home/End, PageUp/PageDown, Insert, Delete, F1-F12, Ctrl+A-Ctrl+Z, Ctrl+[ \ ] | Names only from that list; named keys are encoded by the terminal (application cursor mode is honoured) |
| Wait for | Waits until the text (literal, or a PCRE2 regular expression) appears in the pane's output | 0.1-600 s timeout; patterns are compiled and timed like highlight patterns (1 ms per 200-column row on adversarial rows); the first timeout stops the macro |
| Pause | Waits | 0.01-600 s |
| Send saved password | Sends the saved secret of **the pane's own saved session**, then Enter when chosen | A reference only: the step can carry no text (validation, import and a database CHECK) |
| Stop | Ends the macro successfully | - |

At most 256 steps. Output is matched after escape sequences and carriage returns are removed; a wait only sees output
that arrived after the macro started, and a match consumes the output up to it (two identical prompts need two).

## Running

* **One runner per pane** (`ui/MacroRunner`, GUI thread), built like the logon-action runner (same output matching,
  per-step timeouts, Cancel). A pane runs at most one macro; starting a second one there is refused.
* **Visible state:** a bar above the terminal shows "Macro "x": step 3 of 7: waiting for ..." with **Cancel**; when a
  macro stops early (timeout, cancel, refusal) the reason stays in the bar and is written into the terminal as a note.
  The status text never contains sent text or a secret.
* **Its own pane only.** Everything a runner sends goes to `TerminalSession::sendBytes` / `sendKey` of the pane it was
  started in, never through the broadcast router.
* **Other panes only by an explicit choice.** A button click, a palette command or Terminal > Macros acts on the active
  pane. "Run on Several Panes..." (button context menu, and a palette command per macro) first opens a list of the
  connected panes with only the active pane checked; once more than one is checked it shows the broadcast warning
  ("everything is sent to N panes as if it was typed in each of them, commands included; a saved-password step sends
  each pane's own saved password") and the button reads "Send to N Panes". The default button is Cancel. Each chosen
  pane gets its own runner.
* **Not during a file transfer.** A macro is not started in a pane whose connection a transfer owns; a running macro is
  cancelled when a transfer starts in its pane ("stopped: a file transfer started in this pane"); and the runner checks
  before every send. Button text is refused the same way.
* **Saved password over an unencrypted connection.** Before the first "Send saved password" step of a run over Telnet or
  raw TCP, the same question as for logon actions is asked (default "Don't send"); declining stops the macro and nothing
  is sent. The secret is read from the Windows Credential Manager when the step runs and is not kept. A pane without a
  saved session or without a saved secret stops at that step.

## Recording

Terminal > Macros > Start Recording (or the palette) records what the user types into the active pane, keyboard and
paste, until Stop Recording (menu, palette, or "Stop and Review..." on the red bar above the recording pane).
`ui/MacroRecorder` turns it into steps: printable input becomes a text step (Enter ends it, Backspace edits it), and
recognised keys become key steps; keys without a name (Alt+key, Ctrl+arrows) are left out and counted.

* **Never at a password prompt.** Every input is checked against the broadcast guard's secret-prompt detection (the
  cursor line ends with "password:", "passphrase:", "verification code:", "one-time code:", or contains "password for"
  / "passphrase for" and ends with ":"). Input typed or pasted there is dropped before it is stored anywhere; only the
  number of such answers is kept. The input still reaches the pane: recording does not change what the user sends.
* **Review before saving.** Stopping opens the macro editor with every recorded step, a note saying how many answers at
  password prompts and how many unnamed keys were left out (and that a "Send saved password" step can be added), and
  nothing is stored until **Save**.

## Button bar

A tool bar (View toggle: Terminal > Macros > View: Button Bar) with the global buttons, then a separator and the
buttons of the active pane's saved session. A button runs a macro or sends a fixed text (optionally with Enter) to the
active pane. Right-click: Run on Several Panes..., Edit..., Delete. "+" adds a button or opens Manage Macros and
Buttons. Every visible button is the palette command "Button: <label>", every macro "Macro: Run "<name>"" and
"Macro: Run "<name>" on Several Panes...". Deleting a session deletes its buttons; deleting a macro deletes the
buttons that run it (CASCADE).

## Storage and export

Schema v11 adds `macros` (unique name, case-insensitive), `macro_steps` (kind CHECK; `credential`, `pause` and `stop`
steps must have empty text) and `macro_buttons` (exactly one of macro or text, CHECK; session and macro by foreign key).
Export format 3 adds `macros` (steps by kind) and `buttons` (session by the file-local session key, macro by name) and
a `key` per session. Versions 1 and 2 still import. A full export carries all macros and buttons; a selective export
carries the exported sessions' buttons and the macros they run. The import is previewed like sessions: a macro with the
same name and steps is "already there", another one of that name is a conflict (skipped by default; buttons then use
the existing macro), an identical global button is "already there", a session button comes only with its imported
session, and the preview notes that macros and buttons send text when run.

## Security review

| Threat | Mitigation | Test |
|---|---|---|
| A macro or import smuggles in code or shell expansion | Steps are data from a fixed vocabulary; text is sent as typed; no variables, expressions, file or process access; unknown step kinds are refused by the importer | `test_macros::validationKeepsMacrosToTheVocabulary`, `hostileImportsAreRefused` |
| Secrets stored in the database or an export | A credential step is a reference to the pane's own saved secret; text in it is refused by validation, by the importer and by a database CHECK; exports never contain secrets or credential references | `test_macros::validationKeepsMacrosToTheVocabulary`, `schemaElevenEnforcesItsRules`, `exportAndImportCarryMacrosAndButtonsWithoutSecrets`, `hostileImportsAreRefused` |
| A recording captures a password | Input at a detected password or code prompt is dropped before it is stored; the review shows every step before anything is saved | `test_macro_runner::inputAtASecretPromptIsNeverRecorded`, `test_macro_ui::recordingSkipsSecretPromptsAndIsReviewed` |
| A saved password sent in clear text unasked | Telnet / raw TCP ask before the first credential step of a run; declining sends nothing and stops the macro | `test_macro_runner::credentialStepsUseTheSavedSecretAfterTheGate`, `test_macro_ui::credentialStepsAskBeforeCleartext` |
| A macro or button reaches panes the user did not mean | Active pane only; several panes only through the explicit choice with the broadcast warning (default Cancel); the runner writes only to its own pane | `test_macro_ui::aMacroRunsInItsOwnPaneOnly`, `severalPanesNeedAnExplicitChoiceWithTheWarning` |
| Typed macro input corrupts a file transfer | Not started during a transfer, cancelled when one starts, checked before every send; the session refuses input while a transfer owns it | `test_macro_ui::fileTransfersAndMacrosNeverOverlap`, `test_macro_runner::aBlockedPaneStopsTheMacro` |
| A macro that never ends, or a slow pattern | Every wait has a timeout; Cancel in the bar and the menu; patterns are timed when saved | `test_macro_runner::aWaitThatTimesOutStopsVisibly`, `stopAndCancelEndTheMacro` |
| Secrets in logs or the UI | The runner logs "sends the saved secret", never the text; status texts never contain sent text | `test_macro_runner::credentialStepsUseTheSavedSecretAfterTheGate`, `test_macro_ui::credentialStepsAskBeforeCleartext` |

Each rule was checked by mutation (report, Part 6): removing it from the product makes its test fail.

Residual risks: an imported or recorded text step is typed into whatever the pane shows at that moment (a macro is as
safe as the commands it contains; the import preview says so); a server that prints the expected prompt at the wrong
time receives what follows it, as with any expect script; the password-prompt detection is a heuristic on the cursor
line, so a prompt worded differently is recorded like any other input (the review shows it before saving).

## Tests

`test_macros` (model, cascades, vocabulary, schema v11, upgrade from v10, export/import), `test_macro_runner` (runner and
recorder without a connection), `test_macro_ui` (raw TCP panes against loopback peers: own pane only, transfers,
cleartext question, recording and review, the bar and the palette, the explicit choice of panes).
