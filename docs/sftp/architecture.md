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
| `ui/RemoteEditor` (Phase 12) | "Edit": private download folder, editor launch without a shell, save detection, remote-change check, upload of every save ([remote-editing.md](remote-editing.md)). |
| `SftpService::installPublicKey` (Phase 12) | Append-only `~/.ssh/authorized_keys` update ([../ssh/keys.md](../ssh/keys.md)). |

Phase 12 changed how an upload replaces an existing file (`ConflictPolicy::Overwrite`): the temporary first gets the old
file's permission bits, and with `posix-rename@openssh.com` (which libssh's `sftp_rename` uses when offered) it is renamed
over the old file atomically; the old file is removed first only on servers without that extension. Phase 13: such a
temporary is created with mode 0600 (the server's umask narrows it further) and gets the old file's bits only just before
the rename, so the new content is never readable by an account that could not read the old file, also not in a temporary
left behind by a cut connection. New files are created 0644 as before.

Phase 14: a resumed upload narrows its partial to 0600 only when a file of the target's name exists at that moment and the
partial is open to others (before, it always did, so a resumed *new* file ended as 0600); if the server refuses to narrow
it, the upload starts again in a 0600 temporary. When the old bits cannot be restored, the file stays 0600 and
`TransferProgress::permissionsLost` counts it: the transfer's result and the editor's status message say so.

**Local files (Phase 14).** A download that replaces a local file works the same way: the `.stpart` is created with a
user-only access list, and `platform/windows/PrivateFile::replaceFileKeepingAccess` puts it in place with `ReplaceFileW`,
which leaves the old content until that moment and keeps the old file's access list, attributes and encryption (the list
is compared afterwards and written again if it differs). Where `ReplaceFileW` is not supported, the list is copied to
the new file before a rename. Rights that cannot be restored are reported like those of an upload. A new file inherits
from its folder. Volumes without access lists (FAT, exFAT) have nothing to keep. If a network share refuses to create a
file with an access list, the temporary inherits the folder's rights, as before Phase 14 (logged).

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

Status after Phase 8b; items that Phase 9 addresses say so and are updated when that part lands.

* One SSH connection and authentication per browser (no sharing with the terminal); servers that limit sessions or use
  one-time passwords prompt again.
* Requests are synchronous libssh SFTP calls, one 32 KiB block in flight per transfer (no read-ahead/pipelining), so a
  single transfer's throughput is bounded by the round-trip time; up to 2 transfers run in parallel by default.
* Permissions editor is octal text only (no ACLs). Downloads keep the remote modification time; uploads and ownership
  are not adjusted (a local file that is replaced by a download belongs to the current user afterwards).
* Symlinks are listed but never followed in recursive transfers or deletes (skipped and counted).
* No remote editing. Resume covers single files and (Phase 10) directory transfers.
  Automatic reconnect follows the saved session's policy ([ssh/reconnect.md](../ssh/reconnect.md)).
* Dragging plain files to Explorer uses virtual files (Phase 10): the drop completes at once and Explorer copies in the
  background. A drag that includes folders still downloads at drop time and the drop waits for it. The temporary copies
  are removed when the browser closes. No drop onto a real Explorer window was exercised by the automated tests (see
  below).
* Validated against the asyncssh test double and Linux OpenSSH `internal-sftp` in Docker (Phase 8b), plus read-only
  listings on two public SFTP services.
* `ST_ENABLE_SSH=OFF` excludes the SFTP and forwarding transports and their UI sources. The SFTP path helpers and transfer scheduling core remain available for non-SSH builds.

## Phase 9: drag-and-drop and resume

**Drag-and-drop.** Files and folders dropped from Explorer onto the listing are uploaded into the current directory with
the usual conflict question (once per drop); links are not followed; drops of anything but local files, and drops of the
browser's own rows, are refused. Dragging selected rows (files and folders; links and names Windows cannot store are
left out) offers Explorer a `text/uri-list` that is produced only when the drop target asks for it: the items are
downloaded into `%TEMP%\SecureTerminal-drag-<random>` and the local copies are listed. That folder is removed with the
browser.

**Resume.** A single-file transfer that fails because the connection was lost keeps its `.stpart` partial (local for
downloads, remote for uploads) and reports a `ResumeInfo`: partial path, resolved target, source path, source size and
modification time. The browser keeps these and resubmits them when the next connection is ready (automatic or manual
reconnect). A resumed transfer continues from the partial's size only when the source still has the recorded size and
mtime **and** the last 64 KiB of the partial equal the source at that offset; otherwise it deletes the partial and
restarts, and the transfer list says so ("resumed at N KiB" / "restarted: the source changed").

## Phase 10: directory resume and virtual-file drags

**Directory resume.** A folder transfer interrupted by a lost connection reports a `ResumeInfo` with `directory` set: the
two root folders, the original conflict policy, every file finished so far (relative path, resolved target, size) and,
when a file was in progress, its partial with the same fields as a single-file resume. On the retry the walk keeps a
finished file when its destination still has the recorded size (downloads: and the remote modification time it was
given), continues the file in progress from its verified offset (same size/mtime/64 KiB tail checks as a single file;
a mismatch restarts only that file), copies files not reached yet under the original policy, and removes a partial whose
source disappeared. `abort()` runs twice after a failed copy; the first resume record is kept.

**Virtual-file drag.** Plain files are offered as `CFSTR_FILEDESCRIPTORW` (name, size, modification time, progress UI)
plus one `CFSTR_FILECONTENTS` stream per file, from a COM data object that also implements
`IDataObjectAsyncCapability` (`src/platform/windows/VirtualFileDrag.*`, no Qt). With asynchronous mode Explorer finishes
the drop immediately and copies on its own thread. A file's download starts the first time Explorer asks for its
contents. The streams are created on a helper thread in the multithreaded apartment and handed out as proxies, so
Explorer's `Read` calls go to the MTA over COM and wait there for the download; they never run on, or wait for, the GUI
thread. A failed transfer or a closed browser ends the waiting reads with a read error.

Tests: `test_sftp_resume_docker` (folder upload and download interrupted at about 40 %: finished files keep their inode
or creation time, the file in progress resumes, all sha256 equal, no partial left), `test_virtual_drag` (descriptors,
asynchronous mode, a stand-in drop target in its own apartment reading while the GUI thread pumps nothing) and
`test_sftp_ui::draggingFilesToExplorerUsesVirtualFiles` (24 MiB end to end against the asyncssh server: stream handed
out after 7 ms, data read after 1.3 s, worst GUI gap 9 ms). A drop onto a real Explorer window needs an interactive
desktop and was not exercised.
