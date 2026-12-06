# SFTP architecture (Phase 6)

SFTP is a separate subsystem. It never touches `TerminalSession`, `TerminalView` or the terminal's SSH channel.

```
saved SSH session / Quick Connect
        |
   SftpController (GUI thread, app service; owns one Active per browser)
        |  SessionLauncher::prepare for credentials (CredentialStore), shared HostKeyStore
        v
   SftpConnection (GUI thread)  <--queued signals-->  SftpService (one worker thread)
        |                                                   |
   SftpDirectoryModel / SftpTransferModel               SftpSession (libssh sftp_*, blocking)
        |                                                   |
   SftpBrowser (table view + transfer table)            SshHandshake::establish (own libssh session)
```

| Type (`src/sftp/` unless noted) | Role |
|---|---|
| `SftpPath` | Remote absolute path: lexical `.`/`..` normalisation, `child()`, `contains()`, `isValidName()`. Never uses `QDir`/`std::filesystem`. |
| `SftpTypes` | `SftpFileInfo`, `SftpPermissions`, structured `SftpError`/`SftpErrorKind`, `SftpState` + `canTransition`, `TransferState`, `ConflictPolicy`, `TransferRequest/Progress`. |
| `SftpTransferManager` | Pure scheduling: bounded FIFO queue (1000), max active (default 2), bounded history (200). |
| `SftpSession` | RAII wrapper over libssh SFTP (files, directories, stat/lstat, mkdir, rename, unlink, chmod). |
| `SftpService` | Worker thread, request queue, streaming transfer engine, graceful/immediate close. UI independent. |
| `SftpConnection` | GUI-thread facade; worker callbacks become queued signals; owns the prompt bridge (`QtInteraction`). |
| `SftpDirectoryModel`, `SftpTransferModel` | Qt models, GUI thread only. |
| `ui/SftpBrowser`, `ui/SftpController` | Widget and application service. |

## Decision: separate SSH connection (Option A)

Each SFTP browser opens its **own** SSH connection (own socket, own libssh session, own worker thread) to the same
server, using the same saved session, host-key policy and credential path.

Why not share the terminal's connection:

* libssh's synchronous SFTP API fails with a fatal "Timeout while reading sftp packet size" on a **non-blocking**
  session. The Phase 3 terminal session is non-blocking and poll-driven, so SFTP cannot run on it without rewriting SFTP
  over the raw channel API.
* A blocking SFTP transfer on the terminal's worker would stall terminal I/O.
* Lifetimes stay independent: closing SFTP never ends the terminal and vice-versa.

Cost: one extra TCP connection and authentication per browser (servers with strict `MaxSessions`, or one-time-password
auth, will prompt again). There is no pooling or sharing across sessions.

## Shared SSH code

The connect / host-key verification / authentication sequence was extracted from `SshSession::run` into
`ssh/SshHandshake.{h,cpp}` (`establish()`), and the Qt prompt bridge into `ssh/QtInteraction.{h,cpp}`. Terminal SSH and
SFTP call the same code, so the **same `HostKeyStore` and policy** apply and a changed host key is rejected. There is no
second authentication UI.

## Channels and the future

`establish()` yields an authenticated session; terminal (PTY/shell) and SFTP (subsystem) are consumers. The handshake
layer assumes nothing about one channel per connection. Port forwarding can reuse `establish()` with its own session
(the SFTP pattern) or share the terminal's non-blocking session; that choice is left to the forwarding phase. No
forwarding was implemented.

## State machine

`SftpState`: `Created → Connecting → StartingSubsystem → Ready ⇄ Busy → Cancelling → Closing → Closed`, plus `Failed`.
`canTransition()` rejects illegal transitions (tested).

## Workspace integration

SFTP is **not** a workspace pane. It lives in a bottom "SFTP" dock with one tab per browser, next to the terminal tabs.
`WorkspaceModel` contains no SFTP state and `WorkspaceController` does no SFTP work; `MainWindow` delegates to
`SftpController`. Entry points: Sessions dock context menu and Sessions menu (SSH sessions only), Tab menu / tab
context menu "Open SFTP" (active SSH pane), Quick Connect "Open SFTP" button, and `ActionId::OpenSftp` (no default
shortcut).

## Persistence

Schema v3 adds `sessions.sftp_start_path` (migration v2 → v3). No transfer history, secrets or browser state are
persisted. Restoring a workspace never opens SFTP browsers.

## Paths, symlinks, file types

Listings carry type, size, permissions and mtime from the directory listing (no per-row stat). Symlinks are shown as
links and are **never followed** during directory transfer or recursive delete; they are skipped and counted. Remote
names unsafe on Windows (`..\x`, `CON`, `a:b`, trailing dot/space, ...) are skipped on download. Remote files are never
executed or opened; double-click offers Download only.

## Limitations

* Permissions editor is octal text only (no ACLs).
* No drag-and-drop, remote editing, resume (retry means resubmit) or automatic reconnect.
* `ST_ENABLE_SSH=OFF` excludes the SFTP and forwarding transports and their UI sources. The SFTP path helpers and transfer scheduling core remain available for non-SSH builds.
