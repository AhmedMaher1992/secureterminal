# Connect bar, snapshots and start

## Connect bar

**View > Connect Bar** shows a field to connect from; <kbd>Ctrl+Shift+L</kbd> goes to it. It suggests saved sessions and
recently used hosts while you type.

| Type | What happens |
|---|---|
| the name of a saved session | the session opens |
| `user@host` or `user@host:2222` | an SSH connection |
| `ssh://user@host:2222` | the same |
| `host` or `host:2222` | Quick Connect opens, filled in, and asks for the user name |

Never type a password there. Text with one (`user:password@host`) is refused and not kept anywhere. The field takes no
commands.

## Recent connections

**File > Recent Connections** lists the last ten connections. *Clear Recent List* at its end empties it. For Quick Connect
targets SecureTerminal keeps protocol, host, port and user name, nothing else. Switch off *Remember recent connections* in
**Tools > Options...** and the list is deleted and no longer kept.

## Snapshots

A snapshot is a saved arrangement of windows, tabs and splits with a name.

* **File > Save Snapshot...** saves what is open, in all windows or only in this one.
* **File > Open Snapshot** adds its windows to what is open and connects the sessions.
* **File > Manage Snapshots...** opens, renames, replaces and deletes snapshots.

A snapshot contains which saved sessions and local shells are open and where. It contains no password and no text from a
terminal. Quick Connect panes are left out; the dialog says how many. Snapshots are not part of a session export.

## Sessions that open at start

**Sessions > Startup > Auto Sessions...** chooses sessions, whole folders and at most one snapshot that open whenever
SecureTerminal starts. For one session or folder, *Connect at Start* in its context menu does the same. A session that
cannot connect does not hold up the others.

When SecureTerminal is started to open something, for example from an `ssh://` link, only that opens.

## Notification area

Two choices in **Tools > Options...**, both off at first:

* *Minimise to the notification area*: a minimised window leaves the taskbar.
* *Closing the last window keeps SecureTerminal in the notification area*: connections go on without a window.

Click the icon to get the windows back. Its menu lists open windows, saved sessions and snapshots. **File > Exit** or
*Exit* in the icon's menu ends SecureTerminal.
