# Architecture

SecureTerminal is a native C++20 / Qt 6 terminal and SSH client for Windows 10/11 x64.
Linux and macOS remain future targets, so everything outside `src/platform` and the Windows
credential/ConPTY implementations is portable.

## Layers

```
UI (Qt Widgets)            src/ui        MainWindow, TerminalDemos; src/ui/terminal: TerminalView, TerminalRenderer
                                         (interface), PainterRenderer, TerminalFont, TerminalPalette, KeyMapper
Application services       src/app       Settings, AppPaths
Terminal session (Qt)      src/terminal  TerminalSession (queue, time-sliced parsing, input), TerminalTransport,
                                         LoopbackTransport
Terminal engine (no Qt)    src/terminal/core  Parser, Terminal (state), Screen, Scrollback, Selection, Input,
                                         Unicode, Harness
Protocols                  src/ssh, src/shell  SSH and local-shell transports
Security                   src/security  CredentialStore, HostKeyStore
Storage                    src/storage   SQLite database, migrations, repositories
SSH networking             src/forwarding, src/ssh  forwarding service, jump tunnels, SSH channels
Platform                   src/platform  ProcessHardening, ConPTY, Credential Manager
Common                     src/common    Logger, Redaction (std-only, no Qt)
```

Directories are created only when they contain code. Dependencies point downward only:
`ui -> terminal (session) -> terminal/core -> (nothing)`, `ui -> app -> common`. The engine
(`terminal/core`) depends on nothing but the C++ standard library: no Qt, no transport, no UI. `test_layering` checks the
includes of each folder against these rules.

Where a portable layer needs something from Windows it owns a small interface and a platform file implements it:
`conn/SerialPort.h` and, since Phase 15, `sftp/LocalFiles.h` (access rights of downloaded files, implemented by
`platform/windows/SftpLocalFiles.cpp` in the target `st_sftp_localfiles`).

CMake targets mirror these layers, including optional SSH transport/SFTP/forwarding targets and the
SSH-independent `st_forwarding_core` and `st_sshimport` parser/model targets.

## Terminal pipeline

Terminal search is a UI service over the engine's `LineSource`: `TerminalSearchProvider` scans bounded line batches and returns cell coordinates for the renderer to highlight. It does not take ownership of the session or copy the full scrollback. Terminal logging has two formats: raw recording observes `TerminalSession::enqueue` / `feedNow` before parsing; the plain-text transcript receives rows from the engine's `TerminalCallbacks::lineScrolledOut` (a std::function, the engine stays Qt-free) as they leave the top of the primary screen, and the session formats them once per parse slice. Both append to the same bounded asynchronous `TerminalRecorder` queue. Keyboard and paste input may be routed through `WorkspaceController` to broadcast targets; mouse reporting remains scoped to the source session. Application shortcuts come from one `ShortcutMap` (defaults in `ShortcutRegistry`, user overrides in settings.ini) that both the main window and the terminal view consult.

```
 Transport (SSH / ConPTY / Telnet / Serial / Loopback)
    |  bytes                                                        ^ bytes (keys, paste, mouse, replies)
    v                                                               |
 TerminalSession (Qt, GUI thread) -- queue + time-sliced feed        |
    |                                                               |
    v                                                               |
 +--------------------------- st::term::Terminal (no Qt) -----------+--+
 | Parser (VT500 state machine + UTF-8) -> Terminal (modes, cursor,    |
 | charsets, regions) -> Screen (rows of 16-byte Cells) + Scrollback   |
 | (packed history) ;  Selection ;  encodeKey/encodeMouse/encodePaste |
 +--------------------------------+------------------------------------+
                                  | read-only LineSource (stable line ids), damage info
                                  v
                      TerminalRenderer (interface)  <-  TerminalView (widget: events, scrollbar, geometry)
                        PainterRenderer (QPainter)
```

The full engine design (cell format, scrollback, resize, selection, modes, supported sequences, limits)
is in [terminal-engine.md](terminal-engine.md). Measured performance is in
[performance.md](performance.md).

* `TerminalTransport` ([src/terminal/TerminalTransport.h](../src/terminal/TerminalTransport.h)) is
  the only thing the session knows about a data source. The engine never sees it; it reports replies
  through a `std::function` callback. Phase 1 uses `LoopbackTransport`, which echoes typed keys.
* The renderer receives a read-only view (`LineSource`) plus per-row damage flags. It is an interface, so the
  QPainter implementation can later be replaced by a Qt RHI glyph-atlas renderer without touching the
  engine. One widget paints the whole grid; there is never a widget per cell.

## Rendering strategy

`PainterRenderer` draws per row: merged background runs, then text (consecutive ASCII cells with the same
style become one `drawText`), then underline/strike, then the cursor. Fonts use absolute letter spacing so a
run stays on the cell grid even when the font advance is fractional; cell size is snapped to whole device
pixels for crisp edges at any DPI. `TerminalView` invalidates only the rows the engine marked dirty (plus the
old and new cursor rows). Measured software-raster cost is 1.3 ms for a full 80x24 repaint and 3.3 ms for
120x40 (see performance.md), so a GPU renderer is not justified yet. Direct2D is not chosen: it would tie
the renderer to Windows and bypass Qt's widget compositing for no proven gain.

## Security design (summary)

* Passwords and key passphrases only go through `CredentialStore` (Windows Credential Manager first,
  DPAPI for any blob that must live on disk). SQLite never holds secrets.
* Host keys: explicit verification. Unknown key -> prompt with fingerprint; changed key -> blocking
  warning, never silently accepted. Stored in the app's own known-hosts store, importable from OpenSSH `known_hosts`.
* Logging redacts secrets and PEM key blocks before queuing ([Redaction.cpp](../src/common/Redaction.cpp)),
  forbids newline injection, and never records terminal input by default.
* `hardenProcess()` restricts DLL search paths at startup. Future: secure temp files (exclusive create,
  user-only ACL), canonical-path checks for file and log paths.
* Macros are data (Phase 10): a fixed step vocabulary, no shell interpolation, credential steps by reference only
  ([sessions/macros.md](sessions/macros.md)). Files received over X/Y/ZMODEM go through the SFTP download name rules and
  need the user's confirmation; nothing a remote side sends is executed ([protocols/xfer.md](protocols/xfer.md)).

## Persistence

SQLite via a `UI -> SessionManager -> Repositories -> Database` stack (Phase 4), prepared statements only,
transactional schema migrations tracked in a `schema_version` table, WAL when safe, and a thread-confined
connection (the GUI thread; operations are short and measured, so no storage thread; what the program notes on its own does
not wait for the disk either, see *Durability* in [storage](storage/architecture.md)). Secrets never enter SQLite;
they live in the Windows Credential Manager behind `CredentialStore`. Details: [storage](storage/architecture.md),
[migrations](storage/migrations.md), [credentials](security/credentials.md), [sessions](sessions/sessions.md).
`settings.ini` (`app::Settings`) still holds window/UI/log settings.

## Logging

`st::log::Logger` ([Logger.h](../src/common/Logger.h)): six levels, asynchronous (callers format+redact+enqueue,
one writer thread does file I/O), bounded queue that drops-and-counts instead of blocking, size-based rotation.
Qt messages are forwarded via `qInstallMessageHandler`. Level is configurable with `logging/level` in
`settings.ini` or `SECURETERMINAL_LOG_LEVEL`.

## Local shells (Phase 2)

`LocalShellTransport` (src/shell) implements `TerminalTransport` on top of `ConPtySession` (src/platform/windows).
The terminal engine is unchanged and unaware of ConPTY. Diagram, process creation, shutdown and limitations:
[windows/conpty.md](windows/conpty.md).

## Threading

See [threading.md](threading.md).

## Workspace (Phase 5)

MainWindow -> WorkspaceController -> Workspace (pure model of tabs and split trees) -> ActiveTerminal (session + transport + view). Widgets (`WorkspaceView`) render the model; they are not the source of truth. Details: [workspace/architecture.md](workspace/architecture.md), [shortcuts](workspace/shortcuts.md), [persistence](workspace/persistence.md), [tests and performance](workspace/testing.md).


## SFTP (Phase 6)

A separate subsystem (`src/sftp`) with its own SSH connection per browser, sharing `SshHandshake` (host keys, auth) with the terminal. Not part of the workspace model. See [sftp/architecture.md](sftp/architecture.md).

## Connections beyond SSH (Phase 10)

`src/conn`: `st_conn_core` (standard C++ only: runtime configs, newline mapping, the Telnet state machine) and `st_conn`
(Qt: `StreamTransport` and its Telnet, raw TCP and serial subclasses, the TCP device over `st_net`, the Win32 serial port
behind the `SerialPort` interface). `st_net` (formerly part of `st_ssh`) holds the Winsock helpers without libssh, so
Telnet and raw TCP do not need an SSH build.

```
TerminalSession <-> StreamTransport (GUI thread)  --queued-->  worker: StreamCodec (Telnet | raw mapping)
                                                                          StreamDevice (TcpDevice | SerialDevice -> SerialPort)
```

Nothing protocol-specific reaches the engine or the workspace model: panes still store a saved session id, and
`WorkspaceController` starts any of them through `ActiveTerminal::startConnection()`.


## File transfers over the terminal (Phase 10)

`src/xfer`: `st_xfer_core` (standard C++ only, fuzzed: CRCs, the YMODEM/ZMODEM file header, XMODEM/YMODEM and ZMODEM
engines as pure state machines, the disk side `FolderSink` / `PickedFilesSource`) and `st_xfer` (`TransferWorker`, one
thread per transfer). `ui/TerminalTransfer`, owned by `ActiveTerminal`, sits between the transport and the terminal
through `TerminalSession::setReceiveFilter`; while a transfer runs, received bytes go to it and never to the parser, and
the session refuses input (`setInputBlocked`). Transports gained `writeBinary`, `pendingWrite`, `setBinaryMode` and
`discardPendingWrite`. Details and the security review: [protocols/xfer.md](protocols/xfer.md).

```
Transport --dataReceived--> TerminalSession --receive filter--> TerminalTransfer --feed--> TransferWorker (thread)
    ^                                                                 |                       engine + FolderSink /
    +------------------- writeBinary (credit-limited) <---------------+<---- output ----------  PickedFilesSource
```

## Macros and the button bar (Phase 10)

Model and storage in `src/sessions` (`Macro`, `MacroButton`, schema v11, `MacroRepository`, `ButtonRepository`,
export format 3); `ui/MacroRunner` (one per pane, owned by `WorkspaceController`), `ui/MacroRecorder` (fed by the
controller's keyboard and paste routing), `ui/ButtonBar` (a tool bar of `MainWindow`, also the source of the palette's
button and macro commands) and `ui/MacroDialogs`. A runner writes only to its own pane; other panes are reached only
through `TargetDialog`. Details and the security review: [sessions/macros.md](sessions/macros.md).

## Commands and sending (Phase 16)

`ui/SendQueue`, one per `ActiveTerminal`, is the only way for text that nobody types: paste, buttons, macros, commands, the command window.
It paces, waits at password prompts and behind slow connections, and drops the rest when the pane is locked, its connection ends or a file
transfer starts; callers cannot forget those rules because the queue asks before every write ([send queue](terminal/send-queue.md)).
Buttons became commands in folders (schema v17): `ui/CommandPanel` (dock), one `ui/ButtonBar` per folder that a window shows,
`ui/CommandWindow` with `ui/CommandHistory` ([commands](productivity/commands.md)).

`ui/TextFileIo` holds both directions of [text files](terminal/text-files.md), each with a thread of its own: `FileSource` feeds the queue,
`OutputCapture` takes what `TerminalSession::received` reports (output behind the transfer filter, before the parser). Ending a read that hangs on a
network drive cancels the call (`platform/windows/BlockingIo`). [Anti-idle](terminal/anti-idle.md) is a timer in `ActiveTerminal`.

## Several windows (Phase 15)

`ui/WindowManager` owns what exists once (the workspace, SFTP and forwarding controllers, the list of terminal transfers)
and the list of `MainWindow`s; the first window creates it. The workspace model has a window level, and a tab or pane that
moves keeps its ids and its `ActiveTerminal`: only the view around it is rebuilt. `ui/WorkspaceDrag` (dragging),
`ui/WorkspaceTabBar`, `ui/TabMarks` (marks with their own shapes). Design: [workspace/windows.md](workspace/windows.md).

## Session manager, start-up, locking, scratchpad (Phase 15)

* **Snapshots, auto sessions, recent targets**: `sessions/StartupRepository` (schema 13), `ui/SnapshotDialogs`,
  `ui/AutoStartDialog`, `ui/ConnectBar`, `ui/TrayController`. The connect queue counts a connection for three seconds only
  (`LaunchPolicy::slowConnectMs`). Design: [workspace/startup.md](workspace/startup.md).
* **Credential sets, default session, several sessions at once**: `sessions/CredentialSets`, `sessions/BulkEdit` (schema 14),
  `ui/ActiveSessionsPanel`, `ui/BulkEditDialog`, `ui/CredentialSetsDialog`. Design:
  [sessions/session-manager.md](sessions/session-manager.md).
* **Imports**: `textimport/DelimitedText` (standard C++, fuzzed), `sessions/OtherImports`, `sessions/SecureCrtImport`,
  `platform/windows/PuttyRegistry` (read only). They only build an `ImportBundle`; preview, validation and conflict choices are
  those of the session import.
* **Locking**: `security/PasswordLock` and the attempt limiter (no Qt), `platform/windows/SlowHash` (BCrypt),
  `ui/LockService` (hashes on a thread of its own; the only class that can unlock), `ui/LockWidgets`. The refusals are in
  `WorkspaceController`, so a new command cannot bypass a lock by forgetting to ask. Security note:
  [security/locking.md](security/locking.md). Dialogs that can open on their own go through `ui/Question` (Phase 16):
  `askUnlessLocked()` and `whenUnlocked()`, with a `DialogParent` that knows its window and whether a lock covers it.
* **Scratchpad**: `ui/Scratchpad`, a pane of its own kind without a terminal. Design:
  [workspace/scratchpad.md](workspace/scratchpad.md).

## Release engineering and review fixes (Phase 11)

* **Matching terminal output** (`ui/OutputMatcher`, shared by `MacroRunner` and `LogonRunner`): plain UTF-8 window,
  incremental search (literals byte-wise across chunks; regular expressions per piece of whole lines), runtime budget
  (50 ms of matching per 500 ms of output) that stops the runner with a message. Details: [sessions/macros.md](sessions/macros.md).
* **Secret-prompt guard** (`terminal/SecretPrompt`, standard C++): prompt recognition plus a per-pane `SecretInput` state
  owned by `ActiveTerminal`, consulted by `WorkspaceController`'s keyboard and paste routing for broadcast input and the
  macro recorder. Details: [productivity/broadcast.md](productivity/broadcast.md).
* **Preferences**: `app::Settings` (settings.ini, `UiOptions`) and `sessions::ApplicationSettings` (database) are edited
  by `ui/OptionsDialog`; `ui/Preferences` carries the two values deep widgets read (paste confirmation, download folder).
  Nothing is written to the Windows registry.
* **Identity**: one version in the top-level CMakeLists.txt; `cmake/StVersion.cmake` generates `app/Version.h`,
  the version resource and the manifest (`src/app/resources`) and `securet-version.json` for packaging.
* **Packaging**: `cmake/StInstall.cmake` (install tree, CPack ZIP), `packaging/wix` (per-user MSI), `tools/release.ps1`
  (one-command release with SBOM and hashes), `tools/ci.ps1` and `.github/workflows/ci.yml`.
  Details: [release/packaging.md](release/packaging.md), [release/release.md](release/release.md).

## Phase 12 additions

* **Crash records**: `platform/windows/CrashHandler` (Win32, no Qt) writes a minidump and a short text record to the log
  folder on an unhandled exception, `std::terminate`, a pure call, an invalid CRT parameter or `abort`; nothing is sent.
  Details: [windows/crash-records.md](windows/crash-records.md).
* **SSH keys**: `ssh/KeyGen` (libssh), `ssh/AuthorizedKeys` (pure), `platform/windows/PrivateFile` (user-only files),
  `ui/KeyGenDialog`, `SftpService::installPublicKey`. Details and security review: [ssh/keys.md](ssh/keys.md).
* **Remote editing**: `ui/RemoteEditor` on top of the SFTP transfers, `platform/windows/EditorLauncher` (CreateProcessW,
  one argument, no shell). Details: [sftp/remote-editing.md](sftp/remote-editing.md).
* **UI checks**: the gallery and the dialog checks drive the real application on the Windows platform
  ([windows/ui-checks.md](windows/ui-checks.md)); the 60-minute soak (`tests/soak`) measures memory and handles.

## Phase 13 changes (1.0.0-rc3)

* **Edited remote files** (`ui/RemoteEditor`, `ui/UnsavedEdits`, `SftpController`): a manifest (`edits.json`, no secrets)
  in each private edit folder; closing a browser or the application asks about changes that were not uploaded
  (asynchronous question, `SftpController::requestClose`/`requestCloseAll`); `removeStaleFolders` keeps folders with
  unsaved files and never follows a junction (`platform/windows/PrivateFile::removeTreeNoFollow`); the next start offers
  them. The remote-changed question re-checks the item, the connection generation and the manager after it returns.
  Details: [sftp/remote-editing.md](sftp/remote-editing.md).
* **Uploads that replace a file** (`SftpService`): the temporary is created 0600 and gets the old bits just before the
  rename. Phase 14: downloads treat local files the same way (`PrivateFile::replaceFileKeepingAccess`), and
  `TransferProgress::permissionsLost` reports rights that could not be restored ([sftp/architecture.md](sftp/architecture.md)).
* **Console size** (Phase 14, `ConPtySession`): never fewer than two rows ([windows/conpty.md](windows/conpty.md)).
* **Terminal accessibility** (`ui/terminal/TerminalAccessible`): `QAccessibleTextInterface` over the visible rows (UIA Text
  pattern); `st_uia_walk` and `st_gallery --uia` check the whole UI ([windows/accessibility.md](windows/accessibility.md)).
* **History index** (`terminal/core/Scrollback`): a ring of fixed 32,752-byte blocks instead of `std::deque<LineRef>`
  ([terminal-engine.md](terminal-engine.md)).
* **First tab** (`WorkspaceController::openLocal(..., keepFailedPane)`, `PaneFrame` shell bar): a failed local shell
  stays a pane with the error and a shell chooser.
* **Crash records** (`platform/windows/CrashHandler`): a stack guarantee for every thread through a TLS callback, newest
  10 records kept ([windows/crash-records.md](windows/crash-records.md)).
* **SSH sockets**: `net::closeSocketChecked` detects a second close after `ssh_disconnect` ([decisions.md](decisions.md)).
* **Release**: the third-party sources archive in `tools/release.ps1`; CI on GitHub with pinned actions.
