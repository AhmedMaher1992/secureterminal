# Forwarding threading

| Thread | Owns | Notes |
|---|---|---|
| GUI | `ForwardingController`, `ForwardingConnection`, `ForwardingView`, `OpenSshImportDialog` | never calls libssh or blocks on sockets; worker events arrive as queued signals |
| `ForwardingService` worker (one per connection) | the libssh session, every listening socket and every forwarded stream | the only thread touching them; commands are queued (bounded, 256) and `SocketWaiter::wake()` interrupts its wait |
| `JumpTunnel` bridge (one per connection with jump hosts) | the libssh sessions and channels of the jump hops, after they are established | moves bytes between each hop's `direct-tcpip` channel and a loopback socket pair |

## Jump chain hand-over

`JumpTunnel::open()` runs on the worker (or terminal / SFTP worker) that is establishing the target connection. A hop
is authenticated on that thread through `establishOnSocket`; once its channel to the next hop is open it is moved into
the bridge thread and never touched by the establishing thread again. The establishing thread continues with the next
hop (or the target) using only the loopback socket. The target `SshConnection` holds the tunnel (`adoptTransport`) and
releases it after freeing its own session, so the bridge outlives every user of its socket.

## Shutdown

* `requestDisconnect()` sets the stop token and wakes the worker. Every wait in the worker and in the handshake is
  bounded (poll <= 100 ms) and checks the token. Measured: shutdown with 20 busy streams 6 ms.
* `close()` (graceful) stops rules first (cancelling remote forwards, 2 s bound), then disconnects. The GUI falls back to
  `abort()` after 4 s.
* Destroying the tunnel requests stop, wakes and joins the bridge, then frees channels, connections and sockets last
  hop first.
* A callback after destruction cannot happen: callbacks only post queued events to the `ForwardingConnection`, which is
  destroyed after its service has been joined.

## What is not done on the GUI thread

Binding listeners, accepting, SOCKS parsing, channel opens, remote forward requests and all data relay. The GUI only
edits rule definitions and shows status snapshots.
