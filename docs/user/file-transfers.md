# File transfers in the terminal (ZMODEM, YMODEM, XMODEM)

Panes connected over SSH, Telnet, raw TCP or a serial port can exchange files with programs on the other side: `sz` and
`rz` (ZMODEM), `sb`/`rb` (YMODEM), `sx`/`rx` (XMODEM), boot loaders and similar. Local shells cannot (Windows'
pseudoconsole changes the bytes).

## Receiving

* When a program on the server starts sending (`sz file`), SecureTerminal asks whether to receive. Nothing starts on its
  own: declining stops the program. Switch the offer off with
  **Terminal > File Transfer > Offer ZMODEM Transfers Automatically** or in **Tools > Options...**.
* Or start it yourself: **Terminal > File Transfer > Transfer: Receive Files with ZMODEM...**,
  **Terminal > File Transfer > Transfer: Receive Files with YMODEM...**,
  **Terminal > File Transfer > Transfer: Receive a File with XMODEM...** (XMODEM has no file names: you pick the file).
* You choose the folder (the dialog starts in the download folder from **Tools > Options...**). Every file is confirmed by
  name and size before it is written. An existing file is kept unless you choose *Overwrite* (*Keep both* numbers the new
  file). Names a server could use to escape the folder or to reach a device are refused.
* An interrupted ZMODEM download keeps its partial data; when the same file is sent again into the same folder, it
  continues after checking that the kept part matches (other protocols always start over).
* When another program has the finished file open at that moment, such as a virus scanner, SecureTerminal waits for up to two
  seconds. If that does not help, it says so and tells you where the data is.

## Sending

* When `rz` starts on the server, SecureTerminal asks which files to send; or use
  **Terminal > File Transfer > Transfer: Send Files with ZMODEM...**,
  **Terminal > File Transfer > Transfer: Send Files with YMODEM...** or
  **Terminal > File Transfer > Transfer: Send a File with XMODEM...**.
* Only the files you pick are read, and only their names are sent.

## While a transfer runs

The pane belongs to the transfer: what you type, paste or broadcast does not reach it, macros are stopped. Progress
appears in the **Terminal Transfers** dock. **Terminal > File Transfer > Transfer: Cancel** stops both sides. A server
can never make SecureTerminal run a command (ZMODEM's command feature is always refused).
