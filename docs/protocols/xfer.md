# File transfers over the terminal: XMODEM, YMODEM, ZMODEM (Phase 10)

A pane connected over SSH, Telnet, raw TCP or a serial port can exchange files with the program at the other end
(`sz`/`rz`, `sb`/`rb`, `sx`/`rx` of lrzsz, a device's boot loader, a BBS). A local shell cannot: ConPTY re-renders the
byte stream, so its panes offer no transfer.

## Layers

| Layer | Where | What |
|---|---|---|
| Engines | `src/xfer` (`st_xfer_core`, standard C++ only, fuzzed) | XMODEM (checksum, CRC-16, 1K), YMODEM batch, ZMODEM (hex and binary headers, CRC-16/CRC-32, ZDLE escaping, ESCCTL, streaming with ZCRCG/ZCRCW, ZRPOS error recovery, crash recovery verified by ZCRC, ZSKIP, ZFIN/"OO"). Pure state machines: bytes and the time go in; bytes, progress and decisions come out. No I/O, no clock, no Qt |
| Disk side | `xfer/TransferFiles` | `FolderSink` (receive into one folder the user chose) and `PickedFilesSource` (send exactly the files the user picked) |
| Worker | `xfer/TransferWorker` (`st_xfer`) | One thread per transfer: the engine and all disk I/O. The GUI thread feeds received bytes, grants output credit and answers questions; waits are bounded (100 ms) |
| Pane | `ui/TerminalTransfer` | Owned by `ActiveTerminal`. Sits between transport and terminal engine through `TerminalSession::setReceiveFilter`; asks the user; shows progress in the **Terminal Transfers** panel |

Transports gained three calls, none of them protocol-specific in the engine or workspace model: `writeBinary()`
(bytes as given: no newline mapping or local echo; Telnet still doubles IAC and sends CR as CR NUL unless BINARY is
on), `pendingWrite()` (unsent bytes, for flow control) and `setBinaryMode()` (raw TCP and serial stop their "received
LF as CR LF" mapping while a transfer runs).

## Behaviour

* **Starting.** From the Terminal menu (File Transfer) or the command palette (Transfer: ...): receive or send with
  ZMODEM, YMODEM or XMODEM. ZMODEM is also *detected*: when the remote side prints a ZRQINIT (`sz` is sending) or a
  ZRINIT (`rz` is waiting), the pane asks first. Nothing starts on its own: declining sends the cancel sequence to the
  remote program. Detection can be switched off (Terminal > File Transfer > Offer ZMODEM Transfers Automatically).
* **While a transfer runs** the pane is in transfer mode: received bytes go to the transfer and never to the screen,
  keyboard, paste and mouse input is not sent, broadcast input skips the pane, macros and logon actions cannot write to
  it, terminal replies are dropped. Flow control both ways: the sender produces output only while the transport holds
  less than 1 MiB unsent; when the disk side is 8 MiB behind, the transport stops reading until it caught up.
* **Receiving** always needs the user: a destination folder (or, for XMODEM, which carries no name, a file) and a
  confirmation per file that shows the file's name, size and the destination folder. An existing file is never
  replaced unless the user chooses Overwrite (default: Skip; Keep both numbers the new one, "name (1).ext" up to
  "name (999).ext"; when all of them are taken the file is skipped, never written under the original name). A file
  that appears under the target name while the data arrives is not replaced either: the received data stays in the
  partial (Phase 11). "Receive all new files"
  covers later files that do not exist yet. Remote names go through the SFTP download rules
  (`st::sftp::isSafeLocalFileName`): only the last path component is used, and names Windows could read as anything
  other than one plain file name (devices such as CON, CONIN$ or COM1, also "CON .txt"; the measured list is in
  [sftp/security.md](../sftp/security.md); `..`, drive letters, alternate streams, wildcards,
  control characters, trailing dots or spaces) are refused without asking, never altered. Data goes to
  `.<name>.stpart` and is renamed into place when complete.
* **Sending** reads exactly the files the user picked, and sends only their names (never a local path). A remote `rz`
  cannot ask for a file by name; a remote request with nothing picked gets the cancel sequence.
* **Remote commands** (ZMODEM ZCOMMAND) are always refused: the transfer is aborted and the remote program is told to
  stop. Nothing from the remote side is ever executed or passed to a shell.
* **Crash recovery (ZMODEM).** A cancelled or failed download keeps its `.stpart`. When the same name is offered again
  into the same folder, the receiver asks the sender for the CRC-32 of the kept length (ZCRC) and continues only if it
  matches; otherwise it starts again from zero. Uploads honour a receiver's ZRPOS (for example `rz -r`).
* **Ending.** Every end returns the pane to terminal mode: on success at once, and the remote side's output that
  followed the protocol (its shell prompt) is shown; after a cancel, a failure or hostile input, data still in flight
  is dropped until the line is quiet for 300 ms (at most 5 s). In every case except success or a cancel from the remote
  side, transfer data the connection has not sent yet is dropped (`TerminalTransport::discardPendingWrite`) and the
  remote program is sent the cancel sequence (10 CAN and 10 backspaces, as lrzsz sends it; the protocols need 5).
  Data already inside the SSH channel or the remote pty cannot be recalled: if the remote program died in the middle
  of an upload, that remainder reaches the remote shell as typed text (Ctrl+C clears the line). The summary line ("2 files received into ... (64.0 MiB in 4.7 s, 13.6 MiB/s)") goes into the
  terminal and the panel.
* **Timeouts.** Start 60 s, between blocks or frames 10 s, 10 retries per block or position (`xfer::Timing`).

## Interoperability notes (lrzsz 0.12.20)

* lsz frequently exits after ZFIN without sending "OO"; the receiver ends at the first byte that is not protocol data
  (no 1 s wait).
* lrb (YMODEM receive, as built on Alpine/musl) sends its first 'C' only after a byte arrived; the X/YMODEM sender
  therefore starts with one NUL, which receivers treat as line noise. lrx sends its NAK at once.
* A 'C' or NAK the remote receiver sent just before the user chose "Send" (shown on the screen) starts the send.
* Over Telnet without BINARY, ZMODEM uses ESCCTL (all control characters escaped; the receiver asks the sender for it).
  X/YMODEM over Telnet need a server that passes bytes unchanged.
* lrb and lrx (the X/YMODEM receivers of this lrzsz build) take all data blocks but never answer the final EOT, so a
  menu-started X/YMODEM *upload* to them does not complete: every byte arrives (checked by sha256), then the user
  cancels. lrzsz shows the same with itself: `lsx -> lrx` through two ptys (socat) writes the whole file and hangs,
  `lsb -> lrb` does not start at all, while `lsz -> lrz` completes at once. Downloads from sb/sx complete.
* lrx purges its input after line noise (such as that NUL) and then asks again with 'C' rather than NAK; while block 1
  waits for its ACK, a 'C' therefore repeats block 1 at once (before, the sender waited for the block timeout: 13 s).
* X/YMODEM are stop-and-wait: one block per round trip. Against lrzsz in Docker that is about 2 ms per 1 KiB block
  (0.4-0.55 MiB/s).

## ZMODEM error recovery details

* While streaming, the sender has nothing to wait for: the receiver answers only on errors (ZRPOS). The block timeout
  therefore never repeats a header during streaming (doing so put a stale frame into the data after 10 s and broke
  every upload that took longer than that; found against lrz at 28 MB of a 400 MiB upload).
* A receiver that saw several damaged packets asks several times before the restart reaches it. A ZRPOS for the
  position the sender has just restarted at, within max(1 s, 3 round trips) of that restart, is a copy and is ignored
  (lsz purges its input after a resync for the same reason); the round trip is measured from the first ZFILE to its
  answer. A genuine repeat after the window restarts again, at most 10 times for one position.

## Security review

| Threat | Mitigation | Test |
|---|---|---|
| A remote program writes files the user did not agree to | Nothing is received before the user accepted the transfer and chose the destination; every file is confirmed by name and destination | `test_xfer_ui::remoteSendIsOfferedConfirmedAndReceived`, `declinedOfferCancelsTheRemoteAndWritesNothing`, `defaultQuestionsShowNameDestinationAndSafeDefaults` |
| Path traversal, device names, alternate streams in remote names | SFTP download rules; unsafe names refused unasked; only the last component; no file outside the chosen folder | `test_xfer::remoteNamesAreSanitisedOrRefused`, `folderSinkWritesOnlyWhatWasAllowed`, `test_xfer_ui::hostileRemoteNamesAreRefused`, `test_xfer_docker::hostileRemoteStreams` |
| Overwriting a user's file | Never without Overwrite; Skip is the default; data goes to a partial name first | `test_xfer_ui::existingFileIsNotReplacedUnasked`, `test_xfer::folderSinkWritesOnlyWhatWasAllowed` |
| A remote `rz` (or a hostile peer) reads local files | The sender reads only the picked files and sends names only; nothing picked = nothing sent | `test_xfer_ui::remoteReceiveGetsOnlyThePickedFiles`, `remoteReceiveWithNothingPickedSendsNothing` |
| Remote command execution (ZCOMMAND) | Always refused: abort, cancel sequence, error shown | `test_xfer::hostileZmodemInputIsRefused`, `test_xfer_docker::hostileRemoteStreams` (no file created on the remote side either) |
| Protocol bytes or a hostile stream reach the terminal parser | While a transfer runs, received bytes bypass the terminal; afterwards in-flight data is dropped | `test_xfer_ui::remoteSendIsOfferedConfirmedAndReceived` (no protocol text on screen) |
| Typed or broadcast input corrupts a transfer, or a secret typed into it leaks | Input is not sent while a transfer owns the pane; broadcast skips it | `test_xfer_ui::inputAndBroadcastSkipTheTransferPane` |
| Malformed or endless headers, oversized subpackets, CRC games | Bounded subpackets (8 KiB + 64), CRC checks, retry limits, timeouts; engines fuzzed | `test_xfer::fuzzEveryEngine`, `fuzz_xmodem`, `fuzz_zmodem`, `test_xfer::hostileZmodemInputIsRefused` |
| A transfer that never ends blocks the pane | Bounded timeouts; Cancel in the panel, menu and palette; drain limited to 5 s | `test_xfer::timeoutsEndAnUnansweredTransfer`, `test_xfer_ui::cancelDuringATransferStopsBothSides`, `test_xfer_docker` (pane usable after every end) |
| Memory exhaustion from a fast sender | Transport paused when the worker is 8 MiB behind; output limited by credit; held offer data 256 KiB; trailing data 64 KiB | `test_xfer_docker::oneGibRoundTrip` (1 GiB through both directions) |

Each rule above was checked by mutation: removing it from the product makes its test fail (report, Part 5).

Residual risks: a remote program can still *offer* files and make the pane ask (a nuisance, not a write); X/YMODEM
over a Telnet server that translates bytes fail with CRC errors rather than corrupting a file; a file the user picked
is sent to whatever is on the other end of the connection.

## Tests

`test_xfer` (engines in pairs over a damaging in-memory link under a simulated clock, disk side, worker threads, hex
headers, session end), `test_xfer_ui` (raw TCP panes against loopback peers running an engine; rules above; main window
menus and panel), `test_xfer_docker` (lrzsz over SSH and Telnet: ZMODEM both ways up to 1 GiB, X/YMODEM from the menu,
interrupted and resumed both ways, hostile streams), `fuzz_xmodem_replay` / `fuzz_zmodem_replay` (CTest) and the
libFuzzer targets `fuzz_xmodem` / `fuzz_zmodem`.
