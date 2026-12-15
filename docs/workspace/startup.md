# Snapshots, auto sessions, connect bar, notification area (1.1)

Design note, written before the code (Phase 15 part 3): roadmap items A3, A4, A5 and the rest of A10.

## Snapshots

A snapshot is a saved arrangement: windows with tabs, splits, sizes and positions, under a name. It uses the format of the
stored workspace ([persistence.md](persistence.md)) and so can contain only what that can: saved-session ids, local shells,
titles, ratios, window positions. **No secret and no terminal content**; a test looks for both. Quick Connect panes cannot be
brought back without typing something, so they are left out, and the save dialog says how many.

Table `workspace_snapshots` (schema v13): id, name (unique, case-insensitive), the JSON text, times. Opening one adds its
windows to what is open; an empty window in front is used for the first. Panes whose saved session was deleted ask what to
do, as when the workspace is restored. Snapshots are not part of an export: they refer to this database's session ids.

## Auto sessions

Chosen saved sessions, folders (with everything in them at that moment) and at most one snapshot are opened at start. Table
`auto_start`: one row per entry, each a foreign key with `ON DELETE CASCADE`, so a deleted session leaves nothing behind.

* An explicit launch (`--session`, `ssh://`, `--shell`) opens only what it names, as before.
* Otherwise: the workspace is restored if that is the startup choice, then the auto sessions are opened that it did not
  already bring. The default local terminal opens only when nothing else did.
* **A failing connection never blocks the others or the window.** Every one gets its own tab at once and is started one
  per event-loop turn. The connect queue lets four connect at the same time. Until 1.0 a host that does not answer kept its
  place for the whole timeout (15 s), so four dead hosts delayed everyone else. Now a connection that takes longer than
  **3 seconds**, or waits for the user at a prompt, no longer counts, and the next one starts.

## Connect bar

One field in a tool bar (**View > Connect Bar**). It completes over saved sessions (name, folder, address) and, when that is
allowed, over recently used hosts.

| Typed | Result |
|---|---|
| the name of a saved session | opens it (a saved session wins over a host with the same name; two with the same name: choose) |
| `user@host`, `user@host:port`, `user@[IPv6]:port`, `ssh://user@host:port` | SSH connection, unsaved |
| `host`, `host:port` | Quick Connect, filled in, for the user name |
| anything with a password (`user:secret@host`), a path, a blank or another scheme | refused with the reason; the text is neither logged nor remembered |

It is parsed by `parseConnectTarget`, which uses the checks of `ssh://` addresses. There is no way to give a command.

## Recent connections

**File > Recent Connections** lists the last ten: saved sessions (from their *last used* time) and Quick Connect targets
(table `recent_targets`: protocol, host, port, user name, time; at most 50 rows). **Clear Recent List** deletes the rows and
remembers the time, so older uses of saved sessions disappear from the list, too. Switched off in the options, nothing is
recorded, the stored rows are deleted and the menu says so. No password, and no diagnostic option, is ever part of an entry.

## Notification area

Two options, both **off** by default: *minimise* and *close* to the notification area. While one of them is on, an icon is
there with a menu: open windows, saved sessions by folder, snapshots, New Window, Exit.

* Closing the **last** window hides it; connections go on. Closing one of several windows closes it as always.
* **Exit** (menu of the window or of the icon) ends the application and asks what it always asked: 1.0 asks about edited
  remote files that were not uploaded, not about open connections. That stays as it is.
* Where Windows offers no notification area the options do nothing: a window is never hidden without a way back.

## Targets

| | Target |
|---|---|
| P1 | 8 auto sessions, 4 of them to hosts that do not answer: the 4 good ones are connected within 6 s of the start, and the window reacts all the time (longest gap 250 ms or less) |
| P2 | Saving and opening a snapshot with 3 windows, 20 tabs, 40 panes: 200 ms or less for each, without the connections (Release) |
| P3 | Completion over 2,000 saved sessions: 50 ms or less per typed letter (Release) |
