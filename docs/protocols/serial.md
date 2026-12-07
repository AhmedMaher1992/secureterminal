# Serial ports (Phase 10)

Serial sessions open a Windows COM port through overlapped I/O: `SerialTransport` (a `StreamTransport`) drives a
`SerialDevice`, which talks to the port through the `SerialPort` interface. The Win32 implementation is `WinSerialPort`;
the tests use an in-process double with the same semantics (`tests/unit/serial_double.h`).

**No real or virtual COM port was exercised in Phase 10.** This machine has no serial adapter and no virtual COM driver
(`HKLM\HARDWARE\DEVICEMAP\SERIALCOMM` does not exist), and installing a driver such as com0com was out of scope (it needs
administrator rights). Everything below is verified against the double; the Win32 calls themselves are covered only by
the checklist at the end.

## Settings

| Setting | Values |
|---|---|
| Port | `COM1`-`COM256` only; the path opened is `\\.\COMn` built from that name, so a session or an import can never name another device |
| Baud rate | 50-4,000,000 (the list offers 300-921,600; any value can be typed) |
| Data bits / parity / stop bits | 5-8 / none, odd, even, mark, space / 1, 1.5 (5 data bits only), 2 (not with 5 data bits) |
| Flow control | none, RTS/CTS (the driver owns RTS), XON/XOFF (in both directions) |
| DTR / RTS at open | on or off; changeable while connected (Terminal menu and command palette: Serial DTR, Serial RTS, Send Break) |
| Local echo, Enter sends, received LF as CR LF | as for raw TCP ([rawtcp.md](rawtcp.md)) |
| Reconnect | off / ask / automatic (for an adapter that was unplugged and comes back) |

The port list in the session editor and Quick Connect comes from SetupAPI (the "Ports" class, with the driver's friendly
name, e.g. "COM3 - USB Serial Device") plus any port that is only registered in `SERIALCOMM`.

## Behaviour

* **Reads** keep one overlapped read pending while the terminal wants data (`ReadIntervalTimeout` and
  `ReadTotalTimeoutMultiplier` = MAXDWORD: a read completes as soon as one byte is there, or empty after 200 ms). Above
  1 MiB staged, or while the terminal is behind, no read is issued, so the driver buffer and the configured flow control
  hold the device back.
* **Writes** are accepted in 16 KiB batches; a partial or pending completion is continued until the port took
  everything. The rest of a large paste waits in the transport's bounded input queue (4 MiB).
* **Errors:** "in use" (`ERROR_ACCESS_DENIED` at open) says "COM3 is in use by another program" and is not retried;
  a missing port ("does not exist (is the adapter plugged in?)") and a device that disappears ("was removed or stopped
  responding") are retried by the reconnect policy; settings the driver rejects are reported and not retried.
* **Hot unplug:** a pending operation fails at once; when nothing is pending, a presence check (`ClearCommError`) once a
  second notices it (1,052 ms in the test). The pane shows the reason and, with Ask or Automatic, the reconnect bar.
* **Shutdown:** close cancels pending I/O (`CancelIoEx`) and waits at most one second per operation; a send-break
  request holds the line for the requested time, at most 2 s.
* DTR, RTS and break are requests the worker applies between I/O operations; modem lines (CTS, DSR, RI, DCD) are read
  once a second.

## Manual test checklist (USB serial adapter)

Run with a USB-to-serial adapter (FTDI, CP210x, CH340, PL2303) and, where possible, a loopback plug (TX-RX, RTS-CTS,
DTR-DSR-DCD bridged) or a second adapter with a null-modem cable to a second terminal program.

1. Plug in the adapter. The session editor's port list shows it with the driver's name ("COM5 - USB Serial Port").
2. Open it at 115200 8N1, no flow control, with the loopback plug. Typed text comes back once (local echo off); with
   local echo on, it appears twice.
3. Paste 100 KB of text. It comes back complete and in order; the GUI stays responsive.
4. Switch flow control to RTS/CTS with the loopback plug. Transfer still works; lowering RTS from the menu is ignored.
5. Toggle DTR and RTS from the menu while watching DSR/DCD/CTS on the second end (or a breakout box / multimeter).
6. Send Break; the other end (or a logic analyser) sees a 250 ms break.
7. Open the same port in a second program first: SecureTerminal reports "COM5 is in use by another program" and does not
   retry.
8. With the session open and idle, unplug the adapter. Within about a second the pane says the device was removed; with
   Reconnect = Ask the bar appears. Plug it back and click Reconnect now: the session continues in the same pane.
9. Repeat 8 while text is streaming (the loopback plug and a held key): the error comes from the pending read at once.
10. Close the pane while the adapter streams: the pane closes at once; reopening the port works (no handle left open).
11. Try 300 baud and 921600 baud, 7E1 and 8N2: the second end sees the same framing.
12. Exit the application with the port open: no hang on exit; the port can be opened again by another program.
