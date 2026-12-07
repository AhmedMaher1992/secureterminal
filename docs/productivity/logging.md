# Terminal logging

**Terminal → Start Terminal Logging...** (also in the terminal's context menu and the command palette) opens a dialog
that always shows the warning first: logs record what the server sends, so echoed passwords, tokens, API keys, private
data and server-generated secrets can end up in the file, which is not encrypted. The dialog offers the format, the
timestamp option and the file (defaults from the pane's profile). Pause drops output received while paused; Stop
drains what is queued and closes the file.

## Formats

**Raw** records the bytes received from the transport, before parsing, escape and control sequences included.

**Plain-text transcript** records rendered text, without escape sequences: a line is written when it scrolls off the top
of the primary screen (whether or not scrollback keeps it, so it also works with scrollback 0), soft-wrapped rows are
joined into one line, trailing padding is removed, and when logging stops the visible screen is written up to its last
non-blank row. The engine reports scrolled-out rows through `TerminalCallbacks::lineScrolledOut`; the session formats
them and hands them to the recorder once per parse slice.

What a transcript does *not* contain, by design: full-screen programs on the alternate screen (vim, less, htop ...);
rows that were rewritten in place before scrolling are logged as finally rendered; output that is erased without
scrolling (for example `clear`, which erases the screen) never scrolls out and is therefore not logged; a resize that
reflows the screen does not emit lines.

**Timestamps** (plain text only) prefix each logical line with the local time it was written,
`[yyyy-MM-dd hh:mm:ss.zzz] `. The formatted stamp is cached per millisecond.

## Automatic start

A profile can start logging automatically each time a connection reaches the running state (once per connection;
nothing happens if a manual log is already running). Enabling it in the profile requires confirming the same warning;
each automatic start is announced in the status bar with the file name. The file name comes from a template:

| Token | Meaning |
|---|---|
| `%S` | session name (saved session, else the tab title) |
| `%H` | host (SSH host, the computer name for local shells) |
| `%Y %M %D` | year, month, day |
| `%h %m %s` | hour (24 h), minute, second |
| `%%` | a literal `%` |

Host and session text are reduced to letters, digits, `-`, `_`, `.`, `@` (anything else becomes `_`, leading dots are
removed), so a hostile session or host name cannot escape the folder or form reserved names. An existing file is never
overwritten: `name-2.log`, `name-3.log`, ... are used instead.

## Guarantees kept from Phase 8a

Both formats go through the same bounded queue and recorder worker thread (rotation at 100 MiB by default, 10
files retained). If the queue fills or the disk fails, recording stops with a visible failure; the terminal is never
slowed down or paused because of logging.

Phase 10: the queue grows on demand up to a hard cap of 64 MiB per recorder (data queued or being written counts against
it; it was a fixed 8 MiB). The writer takes up to 4 MiB per batch and writes through a 1 MiB stream buffer. Stopping,
restarting or closing a pane never waits for the disk: a recording that still has data to write is handed to its
worker, which finishes the file on its own. The recorder's state and its `failed()` signal now change together on the
GUI thread (a race let callers see "failed" before the message arrived), and a failed log can be started again.
Measured: 10 of 10 `bench_productivity` runs met all four logging rows on this disk (peak queue 1.2 MiB); under two
competing writers that fsync 64 MiB files continuously the 50 MB/s plain-text row failed visibly in 3 of 10 runs (the
disk delivered less than the 58 MB/s the transcript needs), see [phase10-report.md](../phase10-report.md). Authentication dialogs, clipboard contents and typed input are not recorded
(only what the server sends). The application's diagnostic logger never records terminal payloads.

Measured throughput (Release, this machine): see [testing.md](testing.md).
