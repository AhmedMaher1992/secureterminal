# Telnet (Phase 10)

Telnet sessions (saved or Quick Connect) use `TelnetTransport` (`src/conn`), a `StreamTransport` over a TCP connection
with `TelnetCodec` around the pure state machine `telnet::TelnetProtocol`. Nothing about Telnet reaches the terminal
engine or the workspace model.

**Telnet is not encrypted.** Everything typed, including passwords, crosses the network in clear text. The session
editor and Quick Connect say so, every Telnet and raw TCP pane shows a permanent strip ("Not encrypted: Telnet to
host:23 ...") that cannot be dismissed, and a saved secret is only sent after an explicit confirmation (below).

## Protocol (RFC 854/855, RFC 1143)

| Option | Server side (DO/DONT) | Our side (WILL/WONT) |
|---|---|---|
| ECHO (1) | accepted: the server echoes, local echo goes off | refused (we never echo for the server) |
| SGA (3) | accepted | accepted |
| BINARY (0) | accepted (CR NUL rules off for received data) | accepted (Enter is a plain CR) |
| NAWS (31) | - | offered; the size is sent when enabled and after every resize |
| TTYPE (24) | - | offered; `SEND` is answered with the session's terminal type |
| NEW-ENVIRON (39) | - | **refused** (an explicit setting would answer with an empty list; no variable is ever sent) |
| anything else | refused | refused |

* At connect the client sends `DO SGA, DO ECHO, WILL NAWS, WILL TTYPE`. Until the server agrees to echo, typed text is
  echoed locally (the RFC 854 default).
* Negotiation follows the **Q method** of RFC 1143 per option and side: a state the option is already in is never
  acknowledged, so two correct peers cannot loop. Against a hostile server that keeps toggling, an option is frozen
  after 32 changes (no further answers); a 2,000-command toggle storm got 67 answers in total in the test.
* Subnegotiations are bounded to 1 KiB; longer ones are dropped (counted) and never acted on. `IAC x` inside a
  subnegotiation ends it; `x` is read as a command. Only TTYPE `SEND` (and NEW-ENVIRON `SEND` when allowed) are answered.
* Data: `IAC IAC` is a 0xFF byte; outside BINARY, `CR NUL` is a bare CR and `CR LF` a newline. Sending: IAC is
  doubled, Enter (CR) becomes `CR LF`, the LF of a pasted `CR LF` is not doubled, a bare LF becomes `CR LF`.
* The terminal type answered is printable ASCII without spaces (anything else falls back to `xterm-256color`), so a
  setting can never inject protocol bytes.

## Logon

There is **no automatic login**. Only logon actions the user adds are sent (Logon tab, the same expect/send steps as SSH).
A step that sends the saved secret over Telnet (or raw TCP) first asks: "Send the saved password unencrypted?" with
**Don't send** as the default. Declining stops the script ("the saved secret was not sent over the unencrypted
connection") and nothing is sent. Validation also warns about such a step when the session is saved. A secret saved for
an SSH session is dropped when the session is switched to another protocol.

## Ends and reconnect

The peer closing within 2 s of the user's own input (`exit`, `logout`, Ctrl+D) is a normal end. Any other close, and
network errors, follow the session's reconnect policy (off / ask / automatic, as for SSH); reconnecting continues in
the same pane. Connect timeouts honour the configured value (a black-holed address with 1.5 s ended after 1,549 ms);
closing a pane during a connect is bounded (62 ms measured).

## Tests

* `test_telnet` (13): negotiation from both sides, refusals, NEW-ENVIRON, loop cut-off, CR/BINARY/IAC rules, bounded and
  malformed subnegotiations, hostile TTYPE setting, a 3,000-stream fuzz (chunking must not change anything; replies
  well-formed and bounded), and the transport against `tests/telnet/telnet_double.py` (normal over IPv4 and IPv6, toggle
  storm, oversized/malformed subnegotiation, NEW-ENVIRON, every unknown option refused exactly once, server close,
  reconnect, connect timeout, cancel).
* `test_telnet_docker` (Docker): busybox `telnetd` with `/bin/login` in the Linux test image: login, NAWS before and
  after a resize, vim (including a resize), less (page, search, top), tmux (split, detach, attach, resize), `exit` as a
  normal end. busybox telnetd never asks for TTYPE (TERM stays `dumb`), and it is the only telnetd Alpine packages, so the
  test sets TERM after login; TTYPE is verified against the double.
* `test_conn_ui`: the permanent indicator, the confirmation before a clear-text secret, no automatic login.
* `fuzz_telnet` (libFuzzer, `cmake --preset fuzz`) and `fuzz_telnet_replay` (CTest).
