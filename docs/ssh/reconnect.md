# Automatic reconnect (Phase 9)

One policy for the three things that hold an SSH connection to a saved session: terminal panes, SFTP browsers and
forwarding connections.

## Setting

Per saved SSH session (Session editor, Connection tab, "Reconnect"; schema v7):

| Mode | Behaviour after an unexpected end |
|---|---|
| Off (default, also for every session that existed before Phase 9) | The failure is shown; manual Reconnect still works |
| Ask | A bar offers **Reconnect now** / **Cancel**; nothing happens on its own |
| Automatic | A bar counts down to the next attempt (**Reconnect now** / **Cancel**); attempts follow an exponential backoff with jitter up to the attempt cap (1-100, default 8) |

Quick Connect connections and local shells never reconnect on their own.

## What is retried

`st::ssh::whyNotRetried()` (`src/ssh/Reconnect.*`, standard library only) decides:

| End | Retried |
|---|---|
| Network and server-side failures: DNS failure, refused, unreachable, connect/handshake/channel timeout, handshake failure, reset, connection lost, server disconnect, a failed jump hop (its own kind is kept) | yes |
| Channel closed without exit status and without a local request (server killed the session) | yes |
| Remote exit with a status (the user typed `exit`), local close or disconnect | no, and no bar |
| Authentication failed / no usable method / authentication timeout, prompt cancelled, host key changed / revoked / rejected, key file unusable, invalid configuration, PTY/shell refused, internal errors | **never**; the bar says why ("Not reconnecting: the server's host key changed.") |

A **Cancel** stops the countdown and aborts an attempt in progress; nothing is retried until the user clicks
**Reconnect** in the bar (or uses the manual Reconnect action). A successful connection resets the attempt count.

## Backoff

`ReconnectBackoff`: attempt *n* waits `initial * factor^(n-1)`, capped at `maxDelay`, multiplied by a uniform factor in
`[1 - jitter, 1 + jitter]`. Defaults: 1 s, x2, 60 s cap, jitter 0.25, 8 attempts (1, 2, 4, 8, 16, 32, 60, 60 s nominal).
The jitter keeps many panes that lost the same server at the same moment from reconnecting in lockstep; attempts of
terminal panes additionally go through the workspace connect queue (`LaunchPolicy.maxConcurrentConnects`, default 4).

## Credentials

Every attempt runs the normal launch path. A secret saved in the Windows Credential Manager is read again and reused
silently; a password or passphrase that was typed is asked for again (it was never kept). The host key is verified as on
every connection, so a changed key stops reconnecting instead of being prompted for or accepted.

## Where it lives

| Piece | Role |
|---|---|
| `ssh/Reconnect.*` | Modes, `ConnectionEnd`, retry classification, `ReconnectBackoff` (pure, unit tested) |
| `ui/ReconnectScheduler.*` | GUI-thread state machine (Idle, Waiting, Asking, Connecting, Stopped), countdown, and `ReconnectBar` |
| `ActiveTerminal::connectionEnded` | Reports how a terminal connection ended (failure kind, remote exit, local close, unexpected end) |
| `WorkspaceController` | One scheduler per saved SSH pane; attempts continue **in the same terminal** (screen and scrollback survive), queued like any SSH launch |
| `SftpController` | One scheduler per browser; reconnects into the directory the user was in |
| `ForwardingController` | One scheduler per session's forwarding connection; after a reconnect it restarts exactly the rules that were listening (plus autostart rules); a user disconnect or cancel forgets them |

The manual Reconnect action (Tab menu) still creates a fresh terminal and re-reads the profile.

## Tests

* `test_reconnect`: classification table, backoff growth/cap/jitter band/determinism, scheduler phases (automatic, ask,
  off, cap, cancel, reconnect-now), the bar's countdown and buttons.
* `test_reconnect_docker` (Docker): container stop/start with a terminal pane, a dropped connection, `exit` not
  reconnecting, pause (short pause survives, frozen server times an attempt out), new host keys after a restart, a
  replaced authorized key, Cancel, Ask mode, stored versus typed passphrase, a 10-pane reconnect storm through the
  connect queue, an SFTP browser and a forwarding listener. See [testing.md](testing.md) for the numbers.
