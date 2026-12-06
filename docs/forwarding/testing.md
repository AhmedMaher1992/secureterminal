# Forwarding, jump-host and import validation

## Test targets

The QtTest targets are registered in `tests/CMakeLists.txt`:

| Target | Scope |
|---|---|
| `test_forwarding_pure` | Rule validation and lifecycle transitions; incremental SOCKS5 greeting/request parsing and replies |
| `test_forwarding_service` | Local, remote and dynamic forwarding, lifecycle, limits, cancellation, logging/redaction and transfer behavior |
| `test_jump_hosts` | One and two jump hops, host-key/authentication failures per hop, and SSH consumers through the chain |
| `test_openssh_config` | Parsing, Host/Match/Include behavior, bounds, directive mapping and import conflicts |
| `test_migrations` | Migration from the prior schema through v4 and failure/rollback behavior |
| `test_forwarding_ui` | Forwarding controller and UI integration |
| `bench_forwarding` | Local baseline, startup/shutdown, transfer hashes, direct and multi-hop throughput, concurrent clients and optional soak |

Integration tests use the local `tests/ssh/test_server.py` asyncssh fixture and do not require an external SSH host.
They skip when Python or asyncssh is unavailable. `test_ssh_realworld` uses the local Windows OpenSSH fixture; it is
not a substitute for a Linux OpenSSH server, especially for interactive shell behavior.

## Running

Configure with the project's Windows preset, build Debug and Release, then run `ctest --preset <configuration> --output-on-failure`.
Run `bench_forwarding` from a Release build for the normal benchmark. `bench_forwarding --soak-minutes N --out results.txt`
enables the long-running test and saves measurements. The benchmark requires the same Python/asyncssh fixture.

Run `test_forwarding_service`, `test_jump_hosts`, and `test_openssh_config` under ASan when the selected compiler/runtime
supports it. A successful build alone is not a test result; report executed, skipped and unavailable targets separately.

## Measurement interpretation

The benchmark prints actual values for each run. SSH throughput includes the Python asyncssh server, local echo server,
Winsock and this process; compare it with the raw TCP baseline from the same run. It reports transfer size and SHA-256
equality, working-set growth, service buffer use, observed thread count, simultaneous local/SOCKS clients, GUI event-loop
latency, connection/rule start-stop latency and one-/two-hop connection latency. Do not publish expected or historical
numbers as current measurements. Soak results are valid only when the requested duration completed and the result file
shows no failure, unbounded buffer growth, leaked streams, threads or sockets.

## Windows validation run (2026-11-01)

MSVC 14.44 / Qt 6.8.3 / libssh 0.11.1 validation completed with Debug and Release builds and full suites
(46/46 each), an SSH-disabled Release build and suite (37/37), and a warnings-as-errors build with all five
Phase 7 targeted tests passing. The forwarding, jump-host, import, and migration targets also passed under
MSVC AddressSanitizer. The Release benchmark and a one-minute soak completed: transfer hashes matched at 1, 10,
and 100 MB for direct, one-hop, and two-hop forwarding; the 100 MB event-loop test had a 6 ms worst timer gap;
the soak completed 218 churn cycles and 28 MB with zero errors, 64 KiB buffered at rest, and the service Ready.
Full per-run values are in `build-phase7c/forwarding-benchmark-results.txt` (generated artifact, not a checked-in
baseline). The 100-client checks observed the configured limits of 64 local forwards and 128 SOCKS connections.

`test_ssh_realworld` was registered in the full suites but skipped because Git for Windows `sshd.exe` was not
available. This run therefore does not establish compatibility with a separate Linux OpenSSH server.

## External validation boundary

Real-world OpenSSH validation requires a reachable Linux OpenSSH server and credentials/host-key trust configured for
the test. If unavailable, report it as unavailable; the asyncssh test double verifies the client architecture but not
all server policy differences such as `GatewayPorts` or `AllowTcpForwarding`.
