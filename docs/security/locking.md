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
* Macros (a running one is stopped, a recording ends), buttons, sending a serial break or changing lines
* Closing the pane, its tab or its window, *Close Other Tabs* and the like (locked ones stay), ending the program
* Moving and cloning, disconnecting and reconnecting, starting and stopping a log, starting a file transfer; a transfer offer
  from the server is not shown
* Opening something in a locked window. (Saving a snapshot works while only panes are locked: it contains no output.)

What goes on: the connection, keepalive, automatic reconnect, logon actions, output into the history, file logging, running
transfers and port forwardings.

**Signing out or shutting down Windows is never held up**; the workspace is stored as always. Locks are not stored: after the
next start nothing is locked, and nothing is connected either.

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
with a clock of the test's own.

## Targets

| | Target |
|---|---|
| L1 | Checking a password: at least 100 ms of work on this machine (Release), and no gap of the event loop above 50 ms |
| L2 | Locking or unlocking 3 windows with 40 panes: 100 ms or less, without the hash (Release) |
