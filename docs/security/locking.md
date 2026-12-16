# Locking sessions

Security note, written before the code (Phase 15 part 5): roadmap item A9.

## What a lock is for

You leave the computer for a moment, or share your screen, and nobody should type into an open session, close it or read it.
The connection stays up.

**It is not a replacement for locking Windows (<kbd>Win+L</kbd>).** The lock lives inside this program. Somebody who can use
your Windows account can do without it what they like: end SecureTerminal, start it again and connect with saved passwords,
read its memory with a debugger, or read a log file. The dialog says so in one sentence, and the user guide in full.

| Protects against | Does not protect against |
|---|---|
| typing, pasting, closing, moving, cloning, reconnecting | ending the process (Task Manager, signing out) |
| macros, buttons, broadcast and file transfers into the pane | another copy of SecureTerminal with the saved passwords |
| reading the output: on the screen, in screenshots, through UI Automation, copy and search, when *hide the output* is on | log files that were being written (logging goes on) and whoever can read them |
| guessing the password in the window | other programs of the same user that read memory |

## What can be locked

A lock has a scope and a password of its own. Locks of different scopes add up: a pane with its own lock stays locked when
the window is unlocked.

| Scope | Effect |
|---|---|
| Pane | this pane only |
| Window | every pane of the window, its menus, tool bars and docks (the SFTP browser, too), and opening anything in it |
| All | every window, new windows included |

*Hide the output* is on by default. With it, the pane shows a padlock, the session's name and a field for the password. A
title that a program has set is output, too: the tab shows the session's name meanwhile. Without it the text can be read and
scrolled, and everything else is refused.

## What is refused

The decision is made in **one place, the workspace controller**, not in the widgets: every command that writes into a pane or
changes it asks `isLocked(pane)` first. So a new menu entry or key cannot bypass a lock by forgetting to ask.

* Typing, pasting, dropping, mouse reports, input methods; input that another pane broadcasts
* Macros (a running one is stopped; a recording ends, and what it has is offered for review after unlocking), buttons, sending a serial break or changing lines
* Closing the pane, its tab or its window, *Close Other Tabs* and the like (locked ones stay), ending the program
* Moving and cloning, disconnecting and reconnecting, starting and stopping a log, starting a file transfer; a transfer offer
  from the server is not shown
* Opening something in a locked window. (Saving a snapshot works while only panes are locked: it contains no output.)

* Answering a question of the connection: see *Questions* below

What goes on: the connection, keepalive, automatic reconnect, logon actions, output into the history, file logging, *Receive into File*,
running transfers and port forwardings. The **text against being logged out** ([anti-idle](../terminal/anti-idle.md)) is sent, too: like
the keepalive it was configured by the user beforehand, and nobody can change it or send anything else while the pane is locked.

**Signing out or shutting down Windows is never held up**; the workspace is stored as always. Locks are not stored: after the
next start nothing is locked, and nothing is connected either.

## Questions

Added in Phase 16. Automatic reconnects, logon actions and transfers go on behind a lock, and some of them need an answer: is
this host key right, what is the password, may the saved password be sent in clear text. Until 1.1.0-rc1 those dialogs opened over
the lock. Whoever stood in front of the computer could accept a changed host key without the lock's password, and because the
dialogs are modal for the application, the owner could not reach the field to unlock.

**While a lock covers the place a question belongs to, the question is not shown and cannot be answered.** Nothing counts as
an answer: not "no" either.

| | |
|---|---|
| A question that comes while it is locked | is held back |
| A question that is **open when the lock starts** | is closed at once, and what was typed into it is wiped. It is held back like the others. The alternative, refusing to lock until it is answered, would let a server prevent the lock |
| The place of a terminal's question | its pane: the pane's own lock, its window's or the lock of everything |
| The place of any other question | the window that shows it (an SFTP browser, a port forwarding) |

What happens to what asked:

* **A connection that needs an answer** (terminal, SFTP, port forwarding; a first attempt or a reconnect): the attempt ends.
  Nothing was accepted, sent or stored, it does not count as rejected, and no further attempts run behind the lock. The terminal
  says so in a line. After unlocking, the connection is made again by itself and asks as always.
* **Logon actions and the clear-text question**: they wait at that step, without a timeout, and ask after unlocking. If the
  device ended the connection meanwhile, it is made again.
* **A transfer offer** stays an offer, and **a received file** waits. The remote program decides how long.
* **"The file changed on the server"** (remote editing): the upload waits; the local copy stays as it is.
* **Messages** of the SFTP browser and about an installed key are shown after unlocking.

Every place that opens a dialog was looked at. `test_layering::everyDialogWasDecided` counts them, so a new one cannot be
forgotten. All of them go through `askUnlessLocked()` or `whenUnlocked()` in `ui/Question.h`.

| Opens without a user action | Scopes tested in `test_lock_questions` |
|---|---|
| New host key, changed host key, password, passphrase, keyboard-interactive (terminal) | pane, window, all; locked before, already open |
| The same for an SFTP browser; for port forwarding | window, all; window (a pane's lock does not cover them) |
| "Send the saved password unencrypted?" (logon actions) | pane, window, all; locked before, already open |
| The same in a macro | a lock stops the macro; the open question is closed |
| ZMODEM offer (and the folder or files it asks for next); receive this file? | pane, window, all; already open (while it is locked, offers are not detected at all) |
| "Remote file changed" | window; locked before, already open |
| Messages of the SFTP browser, of remote editing, of *Install Public Key* | window |
| "Not every file could be uploaded" while a browser closes | same code as above, not tested separately |

| Not a dialog, or not possible over a lock | Why |
|---|---|
| Reconnect in *ask* mode | a bar in the pane with two buttons; they are disabled while it is locked (tested for every scope, hidden and readable) |
| Scratchpads: save, discard, overwrite | only after a command of the user, and those are refused; signing out asks nothing |
| Notification area: sessions, snapshots, *New Window*, *Exit* | refused by the controller (tested with everything locked); *Exit* says that something is locked |
| Crash record, edited files and scratchpads recovered from the last run | only at the start, when nothing is locked. They are modal for their window only, so a lock can start from another window: every dialog that is still open over a window that gets locked is cancelled (tested) |
| Everything else (editors, options, imports, file choosers, the Command Manager's names and "delete?", the targets of a command) | opened by the user. They are modal for the application, so no lock can start while they are open |

Residual: a question of a session that is **not** locked is modal as before, so it stands before the password field of a locked
neighbour until somebody answers or cancels it.

## The password

* Chosen when locking (entered twice, at least one character; a short one gives a hint). It is never stored, logged or
  exported, and has nothing to do with passwords of sessions.
* Only a salted slow hash is kept, in memory: PBKDF2-HMAC-SHA-512 from Windows' own cryptography (BCrypt), 16 random bytes of
  salt, 400,000 rounds. It is computed on another thread, so the window never waits. The typed text is wiped after use.
* The comparison takes the same time whatever is wrong.
* Three attempts are free. Then every wrong one must wait: 5, 10, 20, 40, then 60 seconds. The wait belongs to the program,
  not to the pane, so several locked panes do not multiply the attempts.
* **A forgotten password cannot be recovered.** The program has to be ended in Task Manager; the connections end with it.

## Tests that have to exist

Every refused command, for each scope, with a live connection whose peer records what it receives (nothing may arrive); output
that arrives while locked is in the history afterwards; the hidden text is in no picture of the window, in no accessible
property and not reachable by copy or search; a log contains everything; the password and its hash are in no file; the waits,
with a clock of the test's own. Phase 16: every question above, for each scope.

## Targets

| | Target |
|---|---|
| L1 | Checking a password: at least 100 ms of work on this machine (Release), and no gap of the event loop above 50 ms |
| L2 | Locking or unlocking 3 windows with 40 panes: 100 ms or less, without the hash (Release) |
