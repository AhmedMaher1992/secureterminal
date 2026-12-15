# Windows and tabs

## Several windows

**File > New Window** (<kbd>Ctrl+Shift+N</kbd>) opens another window. Every window shows the same saved sessions; a session
opens in the window you open it from.

Closing a window (<kbd>Alt+F4</kbd>) closes its tabs. SFTP browsers and port forwardings in it are not ended: they move to
another open window. Closing the last window, or **File > Exit**, ends SecureTerminal.

*Restore previous workspace* (**Sessions > Startup > Restore previous workspace**) brings back every window that was open
when you chose **File > Exit** or when Windows shut down, with its tabs, splits and position. A window you closed before
that does not come back.

## Moving tabs and panes

Moving changes only where something is shown. The connection, the history, a running log and a running file transfer go on.

| To | Do this |
|---|---|
| Move a tab to a new window | Drag it out of the tab bar and drop it outside every window, or **Tab > Move Tab to New Window** |
| Move a tab to another window | Drop it on the other window, or **Tab > Move Tab to Window** |
| Give a pane a tab of its own | Drag the pane's header onto a tab bar, or **Pane > Move Pane to New Tab** |
| Move a pane into another tab | Drag its header over the tab, wait until the tab opens, and drop it on the side of a pane where it should go, or **Pane > Move Pane to Tab** |
| Move a pane to a new window | Drop its header outside every window, or **Pane > Move Pane to New Window** |

A pane has a header when its tab holds more than one pane. The same commands are in the context menus of tabs, pane headers
and terminals. Esc cancels dragging.

## Clone

**Tab > Clone to New Tab** (<kbd>Ctrl+Shift+K</kbd>), **Pane > Clone to Split** and **Tab > Clone to New Window** open a
second connection to the same target. It signs in again by the usual rules: a password you typed for the first connection is
not kept and is asked for again; a saved password is used as for any new connection.

## Full screen and always on top

**View > Full Screen** (<kbd>Shift+F11</kbd>) hides the menu and the tool bars. The same key, or *Leave Full Screen* in the
context menu of a tab or terminal, brings them back. **View > Always on Top** keeps the window above others. Both apply to
one window.

## What the marks on a tab mean

| Mark | Meaning |
|---|---|
| Filled circle | connected |
| Half-filled circle | connecting or disconnecting |
| Ring | the session has ended |
| Cross | the connection failed |
| Three dots | waiting to connect |
| ! | new output since you last looked at the tab |
| Clock | connected, but no output for 10 minutes (set the time in **Tools > Options...**, *Mark a tab as idle after*) |
| Padlock | the session is locked |
| Sheet of paper | a [scratchpad](locking.md#scratchpad); it has no connection |

The tooltip says the same in words. A saved session can also give its tabs a colour: choose *Tab colour* in the session
editor.

## Sending input to several panes

**Broadcast Input > This Window** sends what you type to every pane of the window you type in, also to tabs in the
background. **Broadcast Input > All Windows** includes the other windows. While it is on, every window shows a red banner in
its status bar.

## Light and dark

**Tools > Options...** has a *Theme*: follow Windows, light or dark. It applies to menus, panels and dialogs; the colours
of a terminal are in its [profile](sessions.md).
