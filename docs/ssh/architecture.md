# SSH transport (Phase 3)

`SshTransport` is a `TerminalTransport` like `LocalShellTransport`: the terminal engine receives raw bytes and
sends raw bytes. Nothing in `src/ssh` decodes, parses or interprets terminal data, and the engine contains no
SSH knowledge.

```
 TerminalView -> TerminalSession -> Terminal engine
                       | (TerminalTransport: open/close/write/resize, dataReceived, setOutputPaused)
                       v
                 SshTransport            GUI thread: staging buffer, coalesced drain, resize coalescing,
                       |                 prompts as signals (answer*() calls come back)
                       v  queued calls
                  SshSession             one worker thread per connection, explicit state machine
                       |
        +--------------+---------------+
        v                              v
  SshConnection                    SshChannel
  (socket, handshake,              (PTY, shell/exec, read, write,
   host key, authentication)        resize, EOF, close)
        |
        v
  net::connectTcp / SocketWaiter (Winsock only here)  ->  libssh 0.11.1 (mbedTLS)  ->  server
```

| Piece | File | Responsibility |
|---|---|---|
| `SshState`, `SshError` | `ssh/SshTypes.*` | States, legal transitions (`canTransition`), 25 classified error kinds (`message` + `detail`) |
| `SshSessionConfig` | `ssh/SshConfig.*` | Host, port, user, ordered auth methods, host-key policy, terminal type, keepalive, timeouts, agent socket, reserved fields (startup command, compression, environment, proxy, jump host), diagnostics recording; `validate()` for untrusted input |
| `parseSshUri` | `ssh/SshUri.*` | `ssh://[user@]host[:port]`, IPv6 in brackets; rejects paths, queries, fragments, passwords, bad ports |
| `net::connectTcp`, `SocketWaiter` | `ssh/net/*` | Cancellable DNS (`GetAddrInfoExW`), IPv4/IPv6 happy-eyeballs-lite (tries each address), connect timeout, TCP keepalive, wake-able poll |
| `SshConnection`, `SshChannel` | `ssh/SshConnection.*` | All libssh calls. Non-blocking with timeouts and cancellation; several channels per connection are possible |
| `SshSession` | `ssh/SshSession.*` | Worker thread, state machine, host-key policy, authentication order, terminal loop, keepalive, recording |
| `SshInteraction` | `ssh/SshInteraction.h` | How the worker asks for decisions/secrets without UI knowledge |
| `SshTransport` | `ssh/SshTransport.*` | Qt adapter: flow control, resize coalescing, signals |
| `HostKeyStore`, `KnownHostsFile` | `security/HostKeyStore.*` | Trust database (OpenSSH `known_hosts` format) |
| `SecureString` | `security/SecureString.h` | Move-only, wiped secret holder |
| Dialogs | `ui/SshDialogs.*` | Quick Connect and the prompt dialogs (the only widget code) |

## State machine

```
Disconnected -> Connecting -> TransportEstablished -> KeyExchange -> HostKeyVerification
   -> Authenticating -> Authenticated -> ChannelOpening -> Running
Any active state -> Closing -> Disconnected
```

`canTransition()` is the single definition of the legal edges and is unit tested (for example: no path reaches
`Authenticating` without passing `HostKeyVerification`). `SshSession::setState` refuses illegal transitions. A failure
in any state records an `SshError`, passes through `Closing`, and ends in `Disconnected`; `onFinished` is called exactly
once, last. A session object is single use. `SshTransport::open()` after `Closed`/`Failed` creates a fresh
`SshSession` from the same configuration, which is the hook a later phase uses for reconnect with backoff.

## Threading model

* **GUI thread**: `SshTransport`, `TerminalSession`, widgets, dialogs. Never blocks on the network or on libssh.
* **Worker thread** (`std::jthread`, one per connection): DNS, TCP connect, handshake, authentication, channel I/O.
  The worker never touches a widget or a Qt object other than posting queued calls to the transport.
* **libssh is used from exactly one thread** (the worker) per session, which is its documented thread-safety rule.
* Cross-thread input: `write()` appends to a 16 MB bounded buffer (fails when full, reported once); `resize()` stores
  the size atomically; `requestDisconnect()` sets a `std::stop_source` and wakes the poll.
* **Waiting**: every blocking step is a loop of non-blocking libssh calls plus `SocketWaiter::wait()`
  (`WSAPoll` on the SSH socket and a private loopback UDP socket used as wake-up). Wake-ups cannot be lost. Two Windows
  findings drove this design: registering `WSAEventSelect` on the socket breaks libssh's own polling of it (the
  handshake never advanced), and `sendto` on a socket that another thread is blocked polling stalls until the poll ends,
  so the wake-up uses a separate sender socket.
* **Prompts**: the worker calls `SshInteraction`, which posts a signal to the GUI thread and waits on a condition
  variable that honours the stop token. Answers arrive through `answerHostKey/answerSecret/answerKeyboardInteractive`.
  Disconnecting while a prompt is open returns promptly (tested).
* **Shutdown**: `~SshTransport` requests disconnect and joins the worker. Callbacks fired during the join only post
  events to the dying object, which Qt discards; a generation counter ignores late events from an old session.

## Flow control

Same scheme as the local shell: the worker reads at most 16 x 64 KB per loop pass; output is appended to a staging
buffer under a mutex and one queued `drain()` is posted per burst. At 1 MB staged the worker stops reading the channel,
so the remote side is throttled by the SSH window. `TerminalSession` pauses the transport through `setOutputPaused()`
when its parse backlog reaches about 250 ms of measured parsing (between 64 KB and 4 MB; Phase 9) and resumes it at a
quarter of that. What is still in flight after a pause is bounded by bytes, not time: the 1 MB staging buffer and
libssh's fixed 2 MB channel window (`WINDOW_DEFAULT`, not configurable in 0.11). While paused the worker does not poll the socket (a readable socket would otherwise turn the wait
into a busy loop). Tested with a 40 MB transfer to a paused terminal (received < 12 MB until resumed) and 300k lines.

## Terminal channel

After authentication: session channel, `pty-req` with the configured `TERM` (default `xterm-256color`, validated) and the
engine's columns/rows, then `shell` (or `exec` when `startupCommand` is set - reserved, not exposed in the UI).
Resizes use `window-change`; the first resize goes out immediately, later ones are coalesced on a 30 ms timer, and a
resize that races channel opening is applied once the shell runs. Output stays raw bytes end to end. EOF ends the session
as a clean disconnect (with the remote exit status when the server sends it).

## Authentication

Methods are tried in configured order and only if the server offers them (`none` probe first). Default order: SSH agent,
keyboard-interactive, password; Quick Connect can pick one method or a key file.

| Method | Notes |
|---|---|
| Password | Preset (first attempt only) or prompted; 3 attempts; `SecureString` |
| Public key | RSA, ECDSA, Ed25519 (tested with ed25519, RSA-3072 and ECDSA-P256 keys, plain and passphrase-protected OpenSSH-format files; legacy PEM files are supported by libssh but untested here); the key file is read into memory, passed to libssh, and wiped; passphrase prompted up to 3 times; the path is validated |
| Keyboard-interactive | Prompts, echo flags and instruction come from the server and go to the UI; any number of prompts and rounds (max 12); answers are `SecureString` |
| Agent | Windows OpenSSH agent pipe and Pageant through an in-process bridge (Phase 9, [agent.md](agent.md)); an AF_UNIX socket (`SSH_AUTH_SOCK` or `agentSocketPath`) through libssh. Skipped when no agent answers. Agent forwarding is a per-session opt-in |

Keys can be generated (Ed25519, RSA 3072/4096, OpenSSH format, user-only file, never overwriting) and public keys
appended to `~/.ssh/authorized_keys` over SFTP (Phase 12, [keys.md](keys.md)).

`~/.ssh/config` is never read implicitly (`SSH_OPTIONS_PROCESS_CONFIG` is off); it can be imported explicitly (Phase 7,
[forwarding/config-import.md](../forwarding/config-import.md)).
A denied method falls through to the next; a transport failure or cancellation stops immediately. Partial success is
continued with the remaining methods.

## Host keys

Decision: **application-owned file in OpenSSH `known_hosts` format** (`<dataDir>/known_hosts`). It is interoperable
(`ssh-keygen -F/-R` work on it) but the application never rewrites `~/.ssh/known_hosts`. Plain host entries, `[host]:port`,
comma-separated names, `@revoked` and (Phase 9) hashed `|1|salt|HMAC-SHA1` entries as written by OpenSSH's
`HashKnownHosts` / `ssh-keygen -H` are matched; wildcard and `@cert-authority` lines are preserved byte-for-byte on
rewrite but not matched (documented limitation). New entries are written in plain form; replacing a key removes a matching
hashed line. Writes are atomic (temp file + rename) and serialized.
`add()` never replaces a different key of the same type; replacing needs the explicit `replace()`.

Flow in `SshSession::verifyHostKey`, after key exchange and before any credential is sent:

| Lookup | Result |
|---|---|
| Match | continue |
| Revoked | fail `HostKeyRevoked` |
| Unknown | policy `Ask` -> dialog (cancel / connect once / accept and save); `Strict` -> reject; `AcceptNew` -> store (TOFU) |
| Changed | **rejected by default.** Only the interactive `Ask` policy can override, through a separate critical dialog (default button "Reject"; "Replace the stored key and connect" is a distinct, non-default button). `Strict` and `AcceptNew` always reject. A plain "accept and save" never overwrites a stored key |

Fingerprints are computed from the key the server presented (libssh hash of the exported public key): `SHA256:` base64
without padding (as `ssh-keygen -lf`) plus legacy `MD5:`. Tests compare them with the output of the real
`ssh-keygen -l` for ed25519, RSA and ECDSA. The host-key algorithm preference starts with the algorithms of keys already
stored for the host, so a stored RSA key is not reported as "changed" just because the server also has an Ed25519 key.
The prompt text states NEW versus CHANGED explicitly and shows the stored fingerprints for a changed key.

## Errors, timeouts, keepalive

`SshError` carries a kind, a user-facing message and the underlying detail (Winsock code and text, libssh text, server
disconnect message). Kinds: DNS failure, refused, unreachable, connect/handshake/auth/channel timeouts, handshake failure,
host key rejected/changed/revoked, authentication failed, no auth methods (with the methods the server offers), cancelled,
key file error, channel/PTY/shell failure, reset, connection lost, server disconnected. Messages never include passwords,
passphrases or key material (tested: a wrong password never appears in an error; the log is scanned for secrets).

Timeouts (all configurable, none on the GUI thread): connect (DNS + TCP) 15 s, handshake 20 s, authentication 60 s per
automatic attempt (prompts wait for the user), channel/PTY/shell 15 s.

Keepalive: TCP keepalive on the socket (interval and, on Windows 10 1703+, count) plus an `SSH_MSG_IGNORE` after the idle
interval to keep NAT/firewall state alive. libssh has no request/reply keepalive, so a dead peer is detected by TCP
keepalive and by read/write errors, not by an SSH-level count; the configuration fields exist for a later backend.

## Diagnostics recorder

`SshSessionConfig::recordOutputPath` (CLI `--ssh-record <file>`) writes the raw bytes received from the server to a file
(capped at 256 MB). It is off by default, logs a warning when on, and never records keystrokes, passwords or anything sent
to the server. Terminal output can contain secrets the server prints, so treat the file as sensitive.

## Windows notes

Winsock use is confined to `ssh/net/SocketWin.cpp`; a POSIX implementation of `net/Net.h` is all a port needs.
Built and tested only on Windows 11 build 22631. Nothing intentionally needs Windows 11, but Windows 10 is **not
validated**: the TCP keepalive count option needs 1703+ and is ignored when unsupported.

## Security review (summary)

| Area | Finding / status |
|---|---|
| Credentials in memory | Passwords/passphrases live in `SecureString` (wiped on destruction, move and clear; moves copy-then-wipe because a moved `std::string` keeps SSO bytes). Residual copies exist inside libssh/mbedTLS and in Qt's `QInputDialog` text; the dialog value is cleared. `QString`/`std::string` temporaries in the Quick Connect form never hold secrets. Key file contents are wiped after import |
| Logs / errors | Redacting async logger from Phase 0; SSH code logs only states, fingerprints (public) and method names. Integration test scans the trace-level log for the password, passphrase and `PRIVATE KEY` |
| Storage | No credential is persisted in SQLite or files; `known_hosts` holds public keys only. Saved secrets live in the Windows Credential Manager behind `CredentialStore` (Phase 4) |
| Host keys | Verified before authentication; unknown needs confirmation; changed rejected by default; revoked rejected; fingerprints verified against ssh-keygen; a failed save is reported, never silently ignored |
| Authentication | Methods only if offered; no downgrade to a method the user did not configure; limited retries; cancellation stops everything; no "none" success is hidden (an accepting server is logged) |
| Networking | Non-inheritable sockets (`WSA_FLAG_NO_HANDLE_INHERIT`); every name is validated before use; DNS and connect are cancellable and time limited; IPv6 literals and zone ids are validated; the descriptor is closed exactly once: libssh closes it in `ssh_free()`, except after `ssh_disconnect()`, which never closes a descriptor given with `SSH_OPTIONS_FD` and then forgets it; `SshConnection::disconnect()` closes it itself in that case (Phase 12: before, every connection closed by the user leaked one socket, found by the soak test; `test_ssh_integration::closingConnectionsDoesNotLeakSockets`) |
| Input validation | Host (no leading `-`, no spaces/control characters), user, port 1-65535, terminal type charset, key path control characters, URI without commands/passwords/paths; limited key file size (1 MB) |
| Concurrency | One libssh user thread; cross-thread state is atomics or mutex-protected; generation counter for late events; destruction joins the worker (tested while connecting, during a flood and while a prompt is open) |
| Resource exhaustion | 16 MB input cap, 1 MB output staging, 4 MB parse backlog cap, 256 MB recorder cap, 12 keyboard-interactive rounds |
| Open items | No automatic redaction of terminal output in the recorder; wildcard/CA `known_hosts` lines not matched; libssh/mbedTLS must be kept up to date (they are built from source by `tools/libssh`) |

## Limitations

Status after Phase 8b; items that Phase 9 addresses say so and are updated when that part lands.

* The Windows OpenSSH agent and Pageant are reached through an in-process bridge ([agent.md](agent.md)); only listing and
  signing are passed on. Neither real agent was running on the development machine: the tests use a scripted pipe agent
  and a fake Pageant window.
* No SSH-level keepalive request/reply (libssh has no API for it): a dead peer is found by TCP keepalive and I/O errors.
* Not implemented: GSSAPI/Kerberos, certificates (`@cert-authority`, user certificates), HTTP/SOCKS proxies in front of
  the first hop (`proxy` is a reserved field), X11 forwarding. Compression is a configuration flag passed to libssh but
  has no UI and is untested.
* Automatic reconnect is per saved session and off by default ([reconnect.md](reconnect.md)); Quick Connect is manual only.
* Environment variables, a startup command and logon actions are per saved session ([sessions/logon.md](../sessions/logon.md));
  Quick Connect has none of them.
* Wildcard and `@cert-authority` `known_hosts` lines are preserved but not matched; hashed entries are matched.
* Validated against Linux OpenSSH 9.7 on Alpine 3.20 in Docker, the asyncssh test double, Rebex and Wing FTP public
  endpoints and a portable Win32-OpenSSH; no other server implementations (Dropbear, network equipment) were tested.
* Windows 10 is not validated (only Windows 11 builds 22631 and 26300).
