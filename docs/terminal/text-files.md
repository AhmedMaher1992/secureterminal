# Text files as input and output (1.2)

Design note, written before the code (Phase 16 part 5): roadmap item B4. Nothing here needs a program at the other end, unlike
X/Y/ZMODEM: a file is typed into the session, or what the session shows is kept in a file.

## Sending

**Terminal > File Transfer > Send Text File...** and **Send Binary File...** put a file into the pane's
[send queue](send-queue.md), so pacing, password prompts, locks, disconnects and *Cancel* work as for everything else.

* The dialog shows the size and the first lines (at most 20, from the first 4 KB) **before** anything is sent, and says that a shell
  runs every line it gets. A file that does not look like text is shown as bytes, with the advice to send it as a binary file. *Send* is
  not the default button.
* Line ends: *Enter* (CR, default: what the Enter key sends), *CR LF*, *LF*, or as they are in the file. *Enter* goes
  through the session's own setting for Enter (raw TCP, serial); the others arrive exactly as chosen. A UTF-8 byte-order mark is not sent.
* Binary: byte for byte. Telnet doubles the byte 255 and sends a NUL after CR unless both sides agreed on binary mode, as the protocol
  demands; the server takes both away again. Raw TCP changes nothing.
  The line delay and the prompt do not apply, the delay per character does (per byte).
* Reading happens on a thread of its own, at most four blocks of 64 KB ahead, so the size of the file does not matter. A slow or dead
  network drive stops the sending, never the window: ending it cancels the read that hangs.
* One pane only, the one in front. Broadcast does not apply. A locked pane refuses.
* A binary file is not started while the session asks for a password or a code.

## Receiving

**Terminal > File Transfer > Receive into File...** writes what the session shows into a file until it is stopped, by *Stop* in the bar above
the terminal or the same menu. As plain text (without escape sequences, CR LF line ends) or byte for byte.

* It is **not** the session log: no name template, no timestamps, no rotation, no "recording" mark in the tab. Both can run at once.
* What goes through X/Y/ZMODEM is not part of it, and neither is what SecureTerminal itself writes into the terminal.
* Asked before a file is replaced; until the end the old file stays as it is. The data is written to `.<name>.stpart` next to it, which
  only this user can open when it is going to replace a file; the result has the access rights of the file it replaces. A new file
  has the rights of its folder. These are the rules downloads follow.
* It ends with the connection and with the pane: the file then holds everything that came, and the bar says why it ended.
* It goes on while the pane is locked, like a session log: the user had started it before.
* A disk that is too slow for the output ends it with a message when 16 MB wait; the window never waits for the disk.
* Output can hold secrets. The dialog says so, as the one for logging does.

## Targets

| | Target |
|---|---|
| F1 | A text file of 100 MB without delays: no gap of the event loop above 50 ms, at most 2 MB of it in memory |
| F2 | Every byte arrives: 20 MB binary (all 256 values) over raw TCP and Telnet, compared by SHA-256 |
| F3 | Receiving 100 MB: complete, no gap of the event loop above 50 ms |
