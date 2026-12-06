# Port forwarding, jump hosts and OpenSSH import (Phase 7)

Forwarding is an independent SSH networking subsystem. It adds nothing to terminal parsing, `TerminalSession`,
`SftpSession`, terminal widgets or the workspace layout.

## Findings that shaped the design

* `SshConnection` (Phase 3) already is a generic, non-blocking, worker-thread-owned libssh session; only the
  *channel opening* was terminal specific (`openTerminalChannel`). `SshChannel` is a generic read/write/EOF/close
  wrapper. Phase 7 adds `ChannelKind` (`Session`, `Sftp`, `DirectTcpIp`, `ForwardedTcpIp`) and the calls
  `openDirectTcpIp`, `listenForward`, `acceptForward`, `cancelForward`.
* `SshHandshake::establish` is the single connect -> host-key -> authenticate sequence shared by terminal, SFTP,
  forwarding and every jump hop.
* libssh's synchronous SFTP needs a blocking session (Phase 6, unchanged: SFTP keeps its own connection).
* libssh accepts an already connected socket (`SSH_OPTIONS_FD`). A jump chain can therefore be presented to the final
  SSH session as a plain byte-stream socket, so terminal, SFTP and forwarding do not know whether the transport is
  direct or proxied.

## Layers

```
ForwardingPanel / ImportDialog (GUI thread, Qt widgets)          src/ui
ForwardingController (GUI thread, app service)                   src/ui
ForwardingConnection (GUI thread facade, queued signals)         src/forwarding
        |  commands / events
ForwardingService (UI independent; ONE worker thread)            src/forwarding
   |  rules (Local/Remote/Dynamic), state machine, limits, Socks5 parser
   |  streams: local socket <-> bounded buffers <-> SshChannel
SshConnection (libssh session, non-blocking)  <-- SshHandshake::establish
   |  optional transport: JumpTunnel (hops bridged as byte streams)
```

Pure code with no UI and no libssh (`st_forwarding_core`): `ForwardTypes` (rules, `ForwardState`, `canTransition`,
limits, validation, bind-address safety), `Socks5` (incremental parser and reply builder), `JumpSpec` (`JumpHop`,
`JumpChain`, ProxyJump parser), `OpenSshConfig` (parser, Host matching, Include, import model).

## One connection, many channels

A `ForwardingService` owns **one** SSH connection (to the saved session's target, through its jump chain if any) and
multiplexes every enabled rule of that session over it as `direct-tcpip` / `forwarded-tcpip` channels. Rules start and
stop independently; a failed rule does not touch the others. Terminal and SFTP keep their own connections, so a saved
session can have terminal + SFTP + forwarding without sharing a libssh session. Sharing the terminal's session was
considered and rejected for now: it would put forwarding I/O on the terminal worker and require changing Phase 3 code;
the cost is one extra login. It is deliberately not ControlMaster-style multiplexing.

## Forwarding types

| Type | Mechanism |
|---|---|
| Local (`-L`) | local listener (loopback by default) -> accept -> `direct-tcpip` channel to dest host:port |
| Remote (`-R`) | `tcpip-forward` global request; server opens `forwarded-tcpip` channels -> we connect to the local destination |
| Dynamic (`-D`) | local listener; SOCKS5 CONNECT (IPv4, IPv6, domain) -> `direct-tcpip`. SOCKS4, BIND and UDP ASSOCIATE are **not supported** (reply "command not supported") |

A rule is `Active` only after the listener is bound (local/dynamic) or the server accepted the forward (remote).
`Active` is never inferred from the SSH state.

## Rule state machine

`Disabled -> Starting -> Active -> Stopping -> Stopped`; `Starting`/`Active -> Failed`;
`Stopped`/`Failed`/`Disabled -> Starting`. `canTransition()` rejects everything else. Individual connections are
exposed as counters (active, total, rejected, bytes in/out) and per-connection events, not as one row each.

## Threading

One worker per `ForwardingService`: the only thread touching that libssh session and every forwarding socket. The GUI
posts commands (mutex-protected bounded queue + `SocketWaiter::wake()`) and receives events as queued signals. The
jump bridge has its own thread (see jump-hosts.md, threading.md).

## Limits (`ForwardLimits`, all configurable)

| Limit | Default |
|---|---|
| concurrent connections per rule | 64 |
| concurrent SOCKS connections per service | 128 |
| buffer per direction per stream | 32 KiB (64 KiB per stream) |
| total buffered bytes per service | 16 MiB |
| pending GUI commands | 256 |
| rules per service | 64 |
| SOCKS handshake timeout / max handshake bytes | 10 s / 600 |

When a limit is hit new connections are refused (SOCKS reply 0x02/0x05, local forward: socket closed) and counted;
existing streams are unaffected. Reading from a source stops while its outgoing buffer is full (backpressure).

## Connection loss

On read/write error, `!ssh_is_connected` or a dead SSH socket: all rules become `Failed` with the error, listeners and
streams are closed, channels freed, the worker leaves its loop and the connection reports `finished`. Saved rules
stay; runtime state is never persisted. Restart is manual. No automatic reconnect.

## Jump hosts

`SshSessionConfig::jumpChain` (vector of `JumpHop`) replaces the old reserved `jumpHost` string. `establish()` builds
a `JumpTunnel` when the chain is not empty and gives the final socket to the target `SshConnection`, which owns the
tunnel. Every hop independently performs connect -> host-key verification (same `HostKeyStore` and policy) ->
authentication -> `direct-tcpip` to the next hop. See jump-hosts.md.

## Persistence

Schema v4 (migration v3 -> v4): `forwarding_rules` (configuration only), `jump_hops` (ordered, structural, per saved
session) and `sessions.forwarding_autostart`. No runtime state, handles or secrets; credentials stay opaque references.

## OpenSSH import

Pure parser -> candidate list (resolved per concrete `Host` alias, first value wins) -> import dialog ->
`SessionManager` with Skip / Create copy / Replace. `ProxyCommand`, `LocalCommand`, `Match exec` are parsed, marked
unsupported and never executed. See config-import.md.

## Non-goals

Automatic reconnect, ControlMaster-style sharing, SOCKS4/BIND/UDP, GSSAPI, compression, command execution.
