# Jump hosts (ProxyJump)

```
target SshConnection --socket-- [JumpTunnel bridge] --direct-tcpip-- hop N --...-- hop 1 --TCP-- first jump host
```

* `SshSessionConfig::jumpChain` is a vector of `JumpHop` (host, port, user, optional per-hop auth methods, optional
  saved-session reference, optional credential reference). 0..8 hops.
* `establish()` builds a `JumpTunnel` when the chain is not empty. Each hop is a full `SshConnection` established through
  `establishOnSocket` (connect, host-key verification, authentication) over the previous hop's loopback socket, then a
  `direct-tcpip` channel to the next hop is opened and bridged to a loopback socket pair. The target session simply
  receives the last socket, so terminal, SFTP and forwarding are unaware of the proxying.
* Failures name the hop: `Jump host 2/2 (host): Authentication failed...`, `... cannot reach host:port through this hop`,
  or `Target host (through 2 jump hosts): ...`. The target is never reported connected unless every hop succeeded; on
  failure the tunnel is destroyed (bridge joined, channels/connections/sockets closed).
* Per-hop secrets: `SshInteraction::hopPassword/hopPassphrase` (default: ask like any password naming the hop's user and
  host); `QtInteraction::setHopCredentials` presets, filled by `SessionLauncher::resolveHops` from the saved session a hop
  refers to. A hop that refers to a saved session inherits its user and authentication when it has none of its own.
* Bridge memory: 32 KiB per direction per hop. The bridge polls at 2 ms while traffic is recent and 20 ms when idle
  (libssh has no readiness hook for channel data).
* Not supported: `ProxyCommand`, following a jump host's own `ProxyJump` on import (list every hop in order),
  connection sharing between sessions.

## Test topology
`test_jump_hosts` starts three asyncssh servers (jump 1, jump 2, target) with different users, passwords and host keys,
plus an echo server, and runs one and two hops with forwarding (local, SOCKS, remote), a terminal, SFTP, wrong secrets at
each hop, strict/changed host keys at each hop, a lost jump host, shutdown mid-transfer, and thread/handle leak checks.
