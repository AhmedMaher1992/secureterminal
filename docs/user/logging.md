# Logging

## Terminal logs

**Terminal > Start Terminal Logging...** records the active pane to a file, either as a plain-text transcript (the lines
as shown, optionally with the time of day) or as raw output (every byte the server sent).
**Terminal > Pause / Resume Terminal Logging** and **Terminal > Stop Terminal Logging** control it. A profile can start
logging automatically on connect, with a file-name template.

**A terminal log can contain secrets**: anything the server shows (passwords that a program echoes, tokens, keys,
private data) ends up in the file, which is not encrypted. Keep logs in a folder only you can read and delete them when
you no longer need them. The default folder is set in **Tools > Options...** (otherwise *Documents\SecureTerminalLogs*).

## The application log

SecureTerminal's own log (`securet.log` in the log folder shown by **Help > About SecureTerminal**) records what the
program does: connections, errors, transfers. It never contains what you type, and passwords or keys are removed from
its messages. Its level is set in **Tools > Options...** (or with the environment variable `SECURETERMINAL_LOG_LEVEL`).
Attach it to bug reports together with the text that **Help > About SecureTerminal** copies.
