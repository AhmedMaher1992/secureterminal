# SSH performance (Phase 3)

Measured on the development machine (Windows 11 22631, Release build, loopback to a local server, 120x40 terminal).
The only SSH servers available were local test doubles, so absolute throughput is bounded by the server, not by the
client; the goal is to find application-side bottlenecks.

| Measurement | Result | Notes |
|---|---|---|
| TCP connect (loopback) | 3 ms | `Connecting -> TransportEstablished` |
| Key exchange (curve25519, chacha20-poly1305) | 13 ms | `KeyExchange -> HostKeyVerification` |
| Authentication (public key) | 14 ms | includes the `none` probe |
| Channel + PTY + shell | 3 ms | `ChannelOpening -> Running` |
| **Connect to running shell** | **about 40 ms** | from the app log of `securet ssh://...` |
| Bulk transfer, terminal behind then resumed | 40 MB in 1.56 s after resume (about 26 MB/s) | `bytes 40000000`; only <12 MB was pulled off the connection while the terminal was paused |
| 300,000 numbered lines (3.7 MB) | 37 s | bound by the Python server writing line by line; client: parse backlog 0 KB, worst event-loop gap 9 ms, working set +8 MB, scrollback capped at the rig's 200,000 lines |
| Same transfer in a Debug build | 18-42 s, backlog up to 1.9 MB, gap 240-540 ms | Debug builds are not representative |

Comparison with the local ConPTY transport (Phase 2, [../windows/conpty.md](../windows/conpty.md)): the local shell tops
out at about 1 MB/s because conhost re-renders everything it forwards. The SSH path has no such stage and moved
bulk data at roughly 25x that rate while staying responsive, so the transport, flow control and engine are not the
limit; the engine's own parse throughput was measured in Phase 1 (about 100-130 MB/s). No application-side bottleneck was
found. Memory stays flat: staging is capped at 1 MB, the parse queue at 4 MB (since Phase 9: about 250 ms of measured parsing, at most 4 MB), input at 16 MB.

Not measured: a real LAN or WAN server, many simultaneous sessions, and CPU percentages (the Windows process-time
counters under-report on this machine, see Phase 1).
