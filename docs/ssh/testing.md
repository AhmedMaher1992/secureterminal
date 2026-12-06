# Testing SSH

## Layers

| Test | Needs | What it proves |
|---|---|---|
| `test_sshconfig` | nothing | URI parsing (hostname, user, port, IPv4, IPv6, percent-encoding, injection attempts, invalid ports), config validation, state machine edges, error text, `SecureString` |
| `test_hostkeys` | nothing | In-memory and OpenSSH-format `known_hosts` stores: unknown / match / changed / revoked, no silent overwrite, atomic writes, preservation of foreign lines, concurrency |
| `test_sshlib` | `ssh.dll`, `ssh-keygen` | Winsock layer (IPv4/IPv6, `localhost`, refused, DNS failure, timeout, cancellation, socket options), waiter wake-ups, fingerprints equal to `ssh-keygen -l` output, encrypted-key detection |
| `test_ssh_integration` | Python + `asyncssh`, `ssh-keygen` | Full client against a scriptable server: every state, host-key policies, passwords, keyboard-interactive, ed25519/RSA/ECDSA keys, encrypted keys, errors, PTY size and `TERM`, Unicode, resize coalescing, Ctrl+C, exit status, network loss, disconnect, reconnect, destruction races, flow control, recorder, log scan for secrets |
| `test_ssh_realworld` | Git for Windows `sshd.exe` + `ssh-keygen` | A genuine OpenSSH server with a real login shell and real programs (vim, less, nano, `yes`, `seq`). **Skips itself** when the server cannot allocate a PTY (see below) |
| `test_public_sftp` | opt-in; credentials in environment | Read-only SSH/SFTP smoke against a selected public endpoint; optionally opens a terminal channel |

Tests that need an external program skip with a message when it is missing, so the suite never depends on a particular
server. All servers are started per run on `127.0.0.1` with random ports, and all keys are generated into a temporary
directory; no credential is stored in the repository. The test passwords in `test_ssh_integration.cpp` only protect
throw-away servers on the loopback interface.

## Running

```bat
ctest --preset debug -R "ssh|hostkeys"
```

Environment variables: `ST_TEST_PYTHON` (Python with asyncssh), `ST_TEST_SSH_KEYGEN`, `ST_TEST_SSHD`,
`ST_TEST_KEEP_DIR=1` (keep the temporary directory with `sshd.log`), `ST_SSH_LIBLOG=1..3` (libssh logs to stderr).

## Setting up the scriptable server

```bat
python -m venv .venv
.venv\Scripts\python -m pip install asyncssh
set ST_TEST_PYTHON=%CD%\.venv\Scripts\python.exe
```

`tests/ssh/test_server.py` accepts the credentials given on its command line, allocates a PTY, and offers a few
commands (`size`, `term`, `exit N`, `flood N`, `bytes N`, `drop`; other lines are echoed as `GOT:`). It is a test double,
not a shell. asyncssh needs a `cryptography` version it supports (2.23.x works with cryptography 46).

## Real OpenSSH

Git for Windows ships an MSYS `sshd.exe` that runs unprivileged: `test_ssh_realworld` generates host and user keys,
writes a minimal `sshd_config` (public-key only, `StrictModes no`, MSYS paths such as `/c/Users/...`), and listens on a
random loopback port. For a Linux server, WSL (`sudo apt install openssh-server`), Docker (`linuxserver/openssh-server`)
or a VM all work with the Quick Connect dialog; the automated tests do not require them.

Known environment issue: in this development environment the MSYS `sshd` could allocate a PTY in one run but failed
afterwards with `openpty: No such file or directory` (also with Git's own `ssh -tt`), so the suite skips. The client
reports that case correctly as a PTY failure.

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
