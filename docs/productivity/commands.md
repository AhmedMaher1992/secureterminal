# Commands: Command Manager, button bars, command window (1.2)

Design note, written before the code (Phase 16 part 4): roadmap items B1 and B2. Both send through the
[send queue](../terminal/send-queue.md), so its rules (lock, password prompt, transfer, disconnect) hold without being repeated here.

## One store

Until 1.1 there were macros and, next to them, buttons. A button already was what is needed here: a name and either a text or a macro.
So the store stays one, and a button becomes a **command**:

| | |
|---|---|
| Command | name, folder, what it does (text with or without Enter, or a macro), where it goes, optionally only for panes of one saved session |
| Folder | a name and an order. One level: a tree in a narrow dock costs more clicks than it saves |
| Button bar | **a folder shown as a bar**. Each window chooses which folders it shows; they are stored with the window |

Nothing is kept twice. A command that is edited in the dock is changed on the bar, and the other way round.

### Migration (schema 17)

`macro_buttons` becomes `commands` with a folder and a target. Every button keeps its id, name, session, text, macro and place, in the
folder **Button Bar**, which every window shows at first: after the update the bar looks as before. The macros themselves are not
touched, and no command is made for them: the Command Manager lists every macro in a last group of its own, **Macros**, so everything
that can be run is in the dock without a second copy that could differ. Deleting a macro deletes the commands that run it, as it
deleted its buttons.

## Where a command goes

| Target | What happens |
|---|---|
| Active pane (default) | sent at once |
| Choose panes | the list of connected panes, with the one in front checked |
| This window | the same list with the panes of this window checked |
| All windows | the same list with every connected pane checked |

**Anything beyond the active pane shows its targets first**, with the warning that broadcast has and *Cancel* as the default. A
locked pane is not in the list. A command for several panes goes into each pane's own queue with that pane's own pacing; a pane that
asks for a password at that moment gets nothing until it has been answered.

## Command Manager (dock)

A tree of folders and commands with a filter. Double click or <kbd>Enter</kbd> runs; new, edit, delete, move (drag or *Move to*),
rename and reorder folders, *Show as Button Bar*. Deleting a folder asks whether its commands go, too. The filter matches name,
folder and text.

## Command window (dock)

An editor for several lines. What is sent: the selection, the line with the cursor, or everything; to the active session, the
sessions selected in *Active Sessions*, the visible ones (every pane of the tabs in front), or all. Beyond the active session the
number of targets is in the button itself ("Send to 4 sessions") and the first use in a run shows the broadcast warning.

* **History**: <kbd>Ctrl+Up</kbd>/<kbd>Ctrl+Down</kbd>, 500 entries, in memory. Storing it is a switch that is off. Switched on, it is
  a file only this user can open (`command-history.json`), not the database: the database never holds what could be a secret.
  Switched off again, the file is deleted.
* **Never in the history**: anything that was sent while one of its targets was at a password or code prompt.
* **Send keys immediately**: every key goes to the targets as it is pressed, nothing is collected. The whole dock turns red and says
  where the keys go; it ends with the same button, with <kbd>Esc</kbd> pressed twice, when the dock loses the focus, and when one of
  its targets is locked. The broadcast rules for password prompts apply.

## Export and import

Format 5 adds `commandFolders` and, for every button, its folder and target. Version 4 and older files are still read. An import runs
nothing. The preview shows for every command **what would be sent** (the text, or the steps of its macro) and where. Commands that go
beyond the active pane are imported with *Choose panes* as their target, with a note: an imported command never reaches all windows
by a single click.

## Security review

| Threat | Mitigation |
|---|---|
| A command reaches panes the user did not mean | active pane only, or the list of targets with the warning and Cancel as the default |
| An imported command does harm | nothing runs on import; preview of the text; targets reduced to a choice; session commands only with their session |
| A password in the history | not entered at a detected prompt; memory only by default; a user-only file when switched on; the guide says what the detection cannot see |
| "Send keys immediately" left on by mistake | red dock, ends with the focus, with a lock and with Esc twice |
| Text in logs | the log names counts, never text |

## Targets

| | Target |
|---|---|
| C1 | 1,000 commands in 50 folders: the dock filters within 30 ms per letter (Release) |
| C2 | A command to 40 panes: 10 ms until every queue has it |
| C3 | Migration of 200 buttons and 200 macros: 200 ms |
