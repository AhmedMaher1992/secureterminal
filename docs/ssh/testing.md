# Testing SSH

## Layers

| Test | Needs | What it proves |
|---|---|---|
| `test_sshconfig` | nothing | URI parsing (hostname, user, port, IPv4, IPv6, percent-encoding, injection attempts, invalid ports), config validation, state machine edges, error text, `SecureString` |
| `test_hostkeys` | nothing | In-memory and OpenSSH-format `known_hosts` stores: unknown / match / changed / revoked, no silent overwrite, atomic writes, preservation of foreign lines, concurrency |
| `test_sshlib` | `ssh.dll`, `ssh-keygen` | Winsock layer (IPv4/IPv6, `localhost`, refused, DNS failure, timeout, cancellation, socket options), waiter wake-ups, fingerprints equal to `ssh-keygen -l` output, encrypted-key detection |
| `test_ssh_integration` | Python + `asyncssh`, `ssh-keygen` | Full client against a scriptable server: every state, host-key policies, passwords, keyboard-interactive, ed25519/RSA/ECDSA keys, encrypted keys, errors, PTY size and `TERM`, Unicode, resize coalescing, Ctrl+C, exit status, network loss, disconnect, reconnect, destruction races, flow control, recorder, log scan for secrets |
| `test_ssh_realworld` | Docker (preferred) or Git for Windows `sshd.exe`; `ssh-keygen` | A genuine OpenSSH server with a real login shell and real programs: vim, less, nano, tmux (split, detach, attach, resize), htop, `yes`, `seq`, Ctrl+C, exit status, host-key fingerprint. **Skips** only when neither server exists |
| `test_ssh_docker` | Docker | Linux OpenSSH: SFTP upload/download/rename/chmod round trips (checked with `sha256sum`/`stat` inside the container), local/remote/dynamic forwarding to services inside the container, a two-container ProxyJump chain to a target with no published port, and a two-hop chain (three containers: the final target sits on a second internal network that only the middle hop can reach) carrying a terminal and a 200 KB forwarded echo |
| `test_agent` | Python with `cryptography` (the asyncssh venv), `ssh-keygen` | Agent protocol helpers, named-pipe agent client against `tests/ssh/fake_agent.py` (identities, sign, refusal, slow agent, disconnect mid-request, malformed reply), Pageant transport against a fake Pageant window, the in-process bridge and its request filter ([agent.md](agent.md)) |
| `test_agent_docker` | Docker, the fake agent | Login with an agent-held key; agent forwarding used by `ssh` in container A to log in to container B; `ssh-add -D` refused; no agent without the opt-in; server policy; pane indicator |
| `test_session_behaviour_docker` | Docker | Environment variables (`AcceptEnv ST_*` in the image), startup command, logon actions with a saved secret, timeout and Cancel, never broadcast ([sessions/logon.md](../sessions/logon.md)) |
| `test_reconnect` | nothing | Reconnect policy: retry classification, backoff growth/cap/jitter, scheduler phases, countdown bar |
| `test_reconnect_docker` | Docker | Automatic reconnect against Linux OpenSSH: stop/start, dropped connection, `exit`, pause, new host keys, replaced authorized key, Cancel, Ask, stored vs typed passphrase, 10-pane storm through the connect queue, SFTP browser, forwarding listener ([reconnect.md](reconnect.md)) |
| `test_public_sftp` | opt-in; credentials in environment | Read-only SSH/SFTP smoke against a selected public endpoint; optionally opens a terminal channel |

Tests that need an external program skip with a message when it is missing, so the suite never depends on a particular
server. A suite whose `initTestCase()` skips is reported by CTest as **Skipped** (not Passed) through
`SKIP_REGULAR_EXPRESSION`, CTest lists it under "The following tests did not run", and the `skip_summary` test writes every
QtTest `SKIP` line with its reason to `build/Testing/skip-summary.txt` (visible with `ctest -V`). Each QtTest also writes
its plain-text log to `build/Testing/qtest/<test>.txt`. All servers are started per run on `127.0.0.1` with random ports, and all keys are generated into a temporary
directory; no credential is stored in the repository. The test passwords in `test_ssh_integration.cpp` only protect
throw-away servers on the loopback interface.

## Running

```bat
ctest --preset debug -R "ssh|hostkeys|corpus"
```

Environment variables: `ST_TEST_PYTHON` (Python with asyncssh), `ST_TEST_SSH_KEYGEN`, `ST_TEST_SSHD`,
`ST_TEST_KEEP_DIR=1` (keep the temporary directory with `sshd.log`), `ST_SSH_LIBLOG=1..3` (libssh logs to stderr),
`ST_TEST_DOCKER_OFFLINE`, `ST_TEST_NO_DOCKER`, `ST_TEST_DOCKER`, `ST_TEST_CAPTURE_DIR` (see below).

## Setting up the scriptable server

```bat
python -m venv .venv
.venv\Scripts\python -m pip install asyncssh
set ST_TEST_PYTHON=%CD%\.venv\Scripts\python.exe
```

`tests/ssh/test_server.py` accepts the credentials given on its command line, allocates a PTY, and offers a few
commands (`size`, `term`, `exit N`, `flood N`, `bytes N`, `drop`; other lines are echoed as `GOT:`). It is a test double,
not a shell. asyncssh needs a `cryptography` version it supports (2.23.x works with cryptography 46).

## Linux OpenSSH in Docker (preferred)

`tests/ssh/docker` builds a small Alpine 3.20 image: OpenSSH with one user `tester`, public-key authentication only
(`AuthenticationMethods publickey`), TCP forwarding allowed (`GatewayPorts no`, no agent/X11/tunnel forwarding),
`internal-sftp`, and bash, vim, less, nano, tmux, htop, coreutils, plus (Phase 9) an OpenSSH client for multi-hop agent
tests; `ST_ALLOW_AGENT_FORWARDING=1` switches agent forwarding on for one container. The client layer
(`openssh-client-default`) was downloaded once from the Alpine CDN on 2026-12-07 with the user's approval; later builds
use the layer cache again. The image contains no key: `DockerSshd`
(`tests/unit/ssh_fixture.h`) generates an ed25519 key per run, passes the public half in `ST_AUTHORIZED_KEY`, and the
entrypoint regenerates host keys on every start. Each container is started with `-p 127.0.0.1::22` (Docker picks a free
port; the fixture refuses any mapping that is not on 127.0.0.1), the fixture waits for sshd's "Server listening" line,
and the container is removed with `docker rm -f` on teardown (`--rm` and the `securet-test=1` label as a safety net).
The ProxyJump case puts the target on an `--internal` Docker network without a published port; only the jump container,
attached to both networks, can reach it.

The image tag is a hash of the three context files, so it is built once and rebuilt only when they change.
`ST_TEST_DOCKER_OFFLINE=1` points the package manager at a dead proxy during the build: the build then succeeds only from
Docker's layer cache and never downloads packages (useful on restricted networks). `ST_TEST_NO_DOCKER=1` disables the
Docker path; `ST_TEST_DOCKER` names the docker executable.

Docker Desktop's Resource Saver pauses its VM when no container has run for 5 minutes; on this machine the resume took
~90 s, during which every API call fails with "Internal Server Error". `DockerSshd::available()` waits up to 3 minutes
for a resume. Keeping any container running (for example
`docker run -d --rm --name securet-keepalive --label securet-test=1 --entrypoint sleep securet-sshd-test:dev infinity`)
avoids the pause during long test sessions.

### Results (2026-12-06, Docker Desktop 25.0.3, OpenSSH on Alpine 3.20)

`test_ssh_realworld` 16/16 and `test_ssh_docker` 8/8 passed in Debug and Release. Recorded numbers:

| Check | Debug | Release |
|---|---|---|
| Ctrl+C on `sleep 120` takes effect | 31-48 ms | - |
| `yes` for 4 s: received / max parse backlog / worst event-loop gap | 6 MB / 4.9 MB / 545 ms | 27 MB / 384 KB / 35 ms |
| Ctrl+C after that flood until the shell answers | 50.7 s (drains ~5 MB already received at ~155 KB/s) | 25 ms |
| `seq 1 500000` (history capped at 200,000 lines) | 12.3-13.4 s, +15-16 MB working set | - |

Phase 9 part 1 (2026-12-07) made the parse step and the high-water mark follow the measured parse rate and removed the
per-line-feed cost of the engine (risk 8 in [decisions.md](../decisions.md)). Same test, now with a 15 s answer bound in
every build and a 100 ms worst-gap bound outside ASan:

| `yes` for 4 s, then Ctrl+C | Debug | ASan (Debug) | Release |
|---|---|---|---|
| received / max parse backlog / worst event-loop gap | 8 MB / 1168 KB / 30 ms | 5 MB / 1099 KB / 31 ms | 22 MB / 10 KB / 20 ms |
| Ctrl+C until the shell answers / bytes still arriving | 2454 ms / 1418 KB | 3638 ms / 1754 KB | 29 ms / 11 KB |

The bytes still arriving after Ctrl+C are what was already in flight (staging buffer, libssh's 2 MB channel window); the
test also asserts that output stops, i.e. `yes` itself was interrupted.

### Captured streams

With `ST_TEST_CAPTURE_DIR` set, the vim, less, nano, tmux and htop cases record the raw bytes the program sent
(`<program>_<cols>x<rows>.bin`) and the screen the live session showed when the capture ended (`.screen`; captures end
before any resize). They are checked in under `tests/corpus/real`, and `test_corpus` replays each one into a fresh
terminal (whole, and split into 1/3/4093-byte pieces) and requires the identical screen text, alternate-screen state and
cursor. The streams exercise mode 1049, scroll regions, DECKPAM, bracketed paste, mouse and focus reporting (vim), OSC
titles and UTF-8 box drawing (tmux). No engine defect was found: all five replays matched the live screens.

## Git for Windows OpenSSH (fallback)

Git for Windows ships an MSYS `sshd.exe` that runs unprivileged: `test_ssh_realworld` generates host and user keys,
writes a minimal `sshd_config` (public-key only, `StrictModes no`, MSYS paths such as `/c/Users/...`), and listens on a
random loopback port. It is used only when Docker is unavailable.

Known environment issue: in this development environment the MSYS `sshd` could allocate a PTY in one run but failed
afterwards with `openpty: No such file or directory` (also with Git's own `ssh -tt`), so that path skips. The client
reports that case correctly as a PTY failure. Git for Windows' sshd is not installed on this machine; the Docker server
is what validated the real-world cases above.

## Public-server smoke test

The optional `test_public_sftp` target uses the application's libssh and SFTP service. Build it with
`-DST_BUILD_PUBLIC_SSH_SMOKE=ON`; it is omitted from normal builds. Set `ST_PUBLIC_SFTP_HOST`,
`ST_PUBLIC_SFTP_PORT`, `ST_PUBLIC_SFTP_USER`, and either `ST_PUBLIC_SFTP_PASSWORD` or `ST_PUBLIC_SFTP_KEY`, then run:

```powershell
ctest --test-dir build-public-smoke -C Release -R '^test_public_sftp$' --output-on-failure
```

Set `ST_PUBLIC_SSH_TERMINAL=1` only for a server that documents interactive SSH shell support. Set
`ST_PUBLIC_SFTP_RESULT_FILE` to write a credential-free record of authentication, subsystem startup, listed entry names,
and any terminal-channel result. The smoke test uses an in-memory accept-new host-key store, lists `/`, and performs
no remote writes or deletes. Published demo credentials should be supplied via environment variables, never committed.

On 2026-11-01 the test passed against `test.rebex.net:22` (`demo` account): SSH authentication, SFTP subsystem,
root listing (`pub`, `readme.txt`), and an SSH terminal channel all passed. It also passed against
`demo.wftpserver.com:2222` (`demo` account): authentication, SFTP subsystem, and root listing (`upload`, `download`).
The Rebex service documents itself as read-only; the test did not attempt writes. These are protocol smoke tests against
public test services, not a substitute for testing against a Linux OpenSSH implementation or production policy.

## Temporary Windows OpenSSH server

For local validation, the official portable Win32-OpenSSH x64 release can be unpacked and `sshd.exe -D -e -f <config>`
run as an unprivileged foreground process on loopback with host keys and a PID file in a writable temporary directory.
No Windows service or firewall rule is required. The 2025-10-22 `10.0.0.0p2-Preview` archive used for the smoke run had
SHA-256 `23F50F3458C4C5D0B12217C6A5DDFDE0137210A30FA870E98B29827F7B43ABA5`; generated host/client private keys and
the temporary server configuration were removed after testing. This Windows server was exercised with the same app
smoke target for public-key SSH, PTY channel, and SFTP listing.

### Reconnect results (2026-12-07, Debug, same Docker setup)

`test_reconnect_docker` 12/12 cases plus init/cleanup. Recorded: a stopped container is noticed 352-357 ms after
`docker stop -t 1`; after `docker start` the pane is back in the same terminal within 8.0-8.4 s of the stop, using 3
attempts (500 ms initial delay in the test, 2 s cap). Ten panes lost at once all reconnect within 251-352 ms after the
server listens again, with at most 4 connection attempts in flight (the connect-queue limit) and 6 queued. Finding: the
SFTP browser case exposed a race in the browser itself (a start-directory reply arriving after the user navigated pulled
the view back to the home directory); `navigate()` now discards a pending start-directory lookup.
