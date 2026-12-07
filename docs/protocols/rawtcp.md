# Raw TCP (Phase 10)

`RawTcpTransport` (`src/conn`): bytes in, bytes out, for devices that speak plain TCP (console servers, PLCs, test
ports). The only processing is optional and configured per session (or in Quick Connect):

| Setting | Effect |
|---|---|
| Local echo | typed printable text, Enter (as CR LF) and Backspace (as `BS SP BS`) are shown locally; escape sequences are not echoed |
| Enter sends | CR (default), CR LF or LF; the LF of a pasted CR LF is not doubled |
| Treat a received LF as CR LF | for peers that end lines with a bare LF |

Like Telnet, raw TCP is **not encrypted**: the pane shows the permanent "Not encrypted" strip and a saved-secret logon
step asks before sending. IPv4 and IPv6 (every resolved address is tried in turn), a total connect timeout, TCP
keepalive, the shared reconnect policy and the flow control of `StreamTransport` (above 1 MiB staged, or while the
terminal is behind, the socket is not read and the sender is throttled by TCP) apply.

Tests: `test_conn` (round trip over IPv4 and IPv6, local echo, refused and black-holed connects, bounded cancel, remote
close classification, flow control under a 64 MiB flood) and `test_conn_ui` (saved session in a pane, automatic
reconnect in place, no reconnect after the user's own `exit`, Quick Connect, indicator, clear-text secret confirmation).
