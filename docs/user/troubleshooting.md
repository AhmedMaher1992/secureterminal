# Troubleshooting

**Where are my settings, sessions and logs?** **Help > About SecureTerminal** lists the data folder (`sessions.db`,
known hosts), the settings file (`settings.ini`) and the log folder. *Copy* puts that list on the clipboard for a bug
report. Saved passwords are in the Windows Credential Manager (*Control Panel > Credential Manager > Windows
Credentials*, entries starting with `SecureTerminal`).

**"Host key changed" and the connection is refused.** The server's identity changed: it was reinstalled, its address
now belongs to another machine, or the connection is being intercepted. Check with the administrator before removing
the old key. See [SSH keys and agent](ssh-keys-agent.md).

**Authentication fails with the agent.** Is the *OpenSSH Authentication Agent* service running (or Pageant), and does
`ssh-add -l` list the key? Is the agent method enabled in the session?

**Nothing happens when `sz` starts.** The ZMODEM offer may be off: **Terminal > File Transfer > Offer ZMODEM Transfers
Automatically**. Local shells cannot transfer files (use SSH to the same machine, or SFTP).

**Broadcast input did not reach a pane.** A pane that shows a password prompt, or is in the middle of answering one,
receives input only from its own keyboard: broadcast is suspended until that answer ends with Enter, Ctrl+C or Ctrl+D.
Panes running a file transfer are skipped too.

**A macro stopped with "too slow for this much output".** Its regular expression could not keep up with the output.
Use a plain text wait, or a simpler pattern that matches one line.

**"COM3 is in use by another program".** Close the other program (a second terminal, an IDE's serial monitor).

**Text looks blurry or too small on a high-resolution display.** SecureTerminal scales per monitor. Choose another font
or size in **Sessions > Terminal Profiles...**.

**Start-up problems.** Run `securet --version` in a command prompt to check the installation. Raise the log level in
**Tools > Options...** to *Debug* and look at `securet.log`. If the session database cannot be opened, SecureTerminal
starts without saved sessions and leaves the file untouched.

**The first tab says the shell could not be started.** The shell chosen with `--shell` or under *Default shell* in
**Tools > Options...** was not found (`--shell cmd.exe`, `powershell.exe` and `pwsh.exe` mean the same as `cmd`,
`powershell` and `pwsh`). The tab shows the message and a bar above it: pick another shell and click **Start**, or
click **Other Program...** to choose an `.exe`.

**SecureTerminal closed unexpectedly (crash).** It writes two files into the log folder: `crash-<date>-<number>.txt`,
a short record (version, time, the kind of error and where it happened), and `crash-<date>-<number>.dmp`, a memory
snapshot of the program's threads for the developers. Nothing is sent anywhere. At the next start SecureTerminal tells
you once where they are and offers to open the folder. The text record never contains terminal content, passwords or
folder names. The `.dmp` file can contain fragments of what the program was handling at that moment (for example a
line of terminal output), so look at what you share; the `.txt` file alone already helps. You can delete both files at
any time. Only the newest 10 pairs are kept; older ones are deleted at start.

**Something is shown that you did not expect.** **Help > About SecureTerminal** shows the exact version and build.
Report problems with that text and the relevant part of `securet.log` (it contains no passwords or typed input).
