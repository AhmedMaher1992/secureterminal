# Several windows, moving and cloning (1.1)

Design note, written before the code (Phase 15 part 2). It covers roadmap items A1, A2, A11, A13 and the window part of
A10.

## One workspace, several windows

```
WindowManager               one per process: settings, the controllers below, the list of MainWindows
   |-- WorkspaceController  owns EVERY ActiveTerminal, in whichever window it is shown
   |-- SftpController, ForwardingController
   `-- MainWindow (1..n)    shows the tabs of one workspace::Window; owns no connection
          `-- WorkspaceView renders the tabs of its window only
```

A window is a third level of the model (`Workspace` > `Window` > `Tab` > panes), not a second workspace. **Moving a tab or a
pane therefore changes only where it is shown.** Its pane id stays the same, and everything that belongs to a connection is
keyed by the pane id and owned by the controller: transport, engine (history, selection, search), logging, running
transfer, macro, logon actions, reconnect scheduler. The `TerminalView` is the same object; only the frame around it is
rebuilt in the other window. The alternative, one controller per window with a hand-over, was rejected: every one of those
objects would have to be moved and reconnected, and each would be a chance to lose a byte or a state.

Model rules, checked by `validate()`: there is always at least one window; a tab belongs to exactly one window; a window's
active tab is one of its own, or none when it has no tab; tab order is per window.

## Moving

| What | Menu | Dragging |
|---|---|---|
| Tab to a new window | **Tab > Move Tab to New Window**, the tab's context menu | drag the tab out of the bar and drop it outside every window |
| Tab to another window | context menu **Move Tab to Window** | drop it on the other window (its tab bar: at that position) |
| Pane to its own tab | **Pane > Move Pane to New Tab** | drag the pane's header onto a tab bar |
| Pane to a new window | **Pane > Move Pane to New Window** | drop the header outside every window |
| Pane into another tab | **Pane > Move Pane to Tab** | hold the header over a tab until it opens, then drop on the half of the pane where it should go |

* A pane shows a **header** (title, marks, drag handle) when its tab has more than one pane. A single pane needs none: its
  tab is the handle.
* The drag carries only the process id and the pane or tab id; a drop from another process is refused. Nothing textual is
  offered, so a tab dropped on an editor does nothing.
* Moving the last tab out of a window closes the window, unless it is the only one.
* A moved pane takes the size of its new place, so the server sees a normal window-size change. That is the only thing it
  can notice.

## What the rest means with several windows

| Feature | Decision |
|---|---|
| Opening a session | in the window it was opened from |
| Shortcuts, command palette, menus | act on the window they are used in: its active tab and pane |
| Button bars, session buttons | every window chooses the folders of commands it shows as bars; they act on its active pane and are stored with it ([commands](../productivity/commands.md)) |
| Command Manager, command window | one per window, the same store and history; *All* in the command window means every window |
| **Broadcast input** | one state for the application, shown as the red banner in **every** window. **Active Pane** and **Selected Panes** as before (the selection lists the panes of all windows). **Entire Workspace** becomes **This Window**: the panes of the window in which you type. Reaching all windows needs the separate mode **All Windows**. A window that is hidden behind another never receives input by surprise. |
| Sessions dock | one per window, the same tree; changes show up everywhere |
| SFTP and Port Forwarding docks | a browser or forwarding appears in the window that opened it. When that window closes while others are open, it **moves** to another window: transfers, rules and unsaved edits go on |
| Terminal Transfers dock | one list for the application, shown in each window; it opens in the window that has the pane |
| Closing a window | closes its tabs (as closing the tabs would). Closing the last window quits |
| **Exit** | quits with all windows; the workspace is saved first, with every window |
| **Restore workspace** | all windows that were open at **Exit**, or when Windows ends the session, with tabs, splits and positions. A window that was closed on its own before is not part of it, like a tab that was closed |
| Reopen Closed Tab | the history is the application's; the tab opens in the window where the command is used |
| Dialogs (host key, password, ZMODEM) | over the window that shows the pane at that moment |

<kbd>Alt+F4</kbd> closes the window it is pressed in. With one window that quits, as before.

### Stored form

`workspace_state` gets format version 2: a list of windows, each with its tabs, active tab, position (Qt's geometry data)
and *always on top*. Version 1 is read as one window. A window whose stored position is on a screen that no longer exists is
moved to one that does (Qt's `restoreGeometry`).

## Clone

**Clone to New Tab / Split / New Window** opens a second connection to the same target. A saved session is launched again
from the database, a Quick Connect pane from its configuration, a local shell from its program and start folder.
**Nothing typed is copied**: the configuration of an unsaved pane never contained a secret, and the password or code is
asked again (a saved secret is read again by the usual rules, host keys are verified again). A diagnostic output recording
(`--ssh-record`) is not cloned. History, screen and logging belong to the first connection.

## Full screen and always on top

Per window, under **View**. Full screen hides the menu bar and the tool bars; tabs and the status bar stay, because the
status bar carries the broadcast warning. The way back is the same shortcut, the command palette and every context menu.
*Always on top* changes the native window directly, so the window is not recreated and nothing flickers.

## Marks on tabs

Until 1.0 a tab had a coloured dot for its connection state. Now:

| Mark | Meaning | Without colour |
|---|---|---|
| State | connection state of the active pane | shape: filled disc (connected), half disc (connecting), ring (ended), cross (failed), dots (waiting) |
| New output | output arrived since the tab was last visible | an upright bar with a dot (`!`) |
| Idle | connected, but no output for longer than the time in the options (10 minutes; 0 = off) | a clock |
| Locked | the pane is locked (part 5) | a padlock |
| Colour | optional, chosen in the saved session | named colour; the name is in the tooltip and the accessible name |

A tab is *viewed* while it is the current tab of a window that is not minimised. New output is counted from the bytes
received, once a second, so a flood costs nothing. Messages of SecureTerminal itself do not count. Every mark is in the
tooltip and in the tab's accessible name ("web-1, Connected, new output").

The colour is one of eight names, not a free value: it is readable in both themes, can be said aloud, and an import cannot
smuggle anything in.

## Theme

**Tools > Options > Appearance**: follow Windows (default), light, dark. It changes the application's own widgets at once;
the colours of a terminal belong to its profile and do not change.

## Targets

Written before any measurement (see `build/p15/notes.md` and the Phase 15 report):

| | Target |
|---|---|
| W1 | Moving a tab with a 100,000-line history to another window: 50 ms or less (Release, median of 20), whatever the history size |
| W2 | A flood running while its tab moves 20 times: every byte arrives, in order |
| W3 | A ZMODEM transfer running while its tab moves: the file arrives with the right SHA-256 |
| W4 | Marks: the once-a-second check of 50 panes takes 1 ms or less |
