# Saved sessions

| Concept | Class | Lives in |
|---|---|---|
| Saved session (configuration) | `SavedSession` | `sessions/Model.h` - plain value, no transport, no secret |
| Folder / profile / app settings | `Folder`, `TerminalProfile`, `ApplicationSettings` | same |
| Operations | `SessionManager` | `sessions/` |
| Persistence | repositories + `Database` | `sessions/`, `storage/` |
| Runtime configuration | `LaunchPlan` (`LocalShellConfig` / `SshSessionConfig` + secrets + profile) | `SessionLauncher` |
| Active session | `TerminalSession` + transport + `TerminalView` (a tab) | `MainWindow` |

A `LaunchPlan` is a snapshot: editing or deleting the saved session afterwards does not affect a running tab, and
opening the same saved session twice gives two independent tabs.

```
SavedSession -> SessionLauncher::prepare -> LaunchPlan -> MainWindow::launchLocal / launchSsh
             (loads profile + secret, records last-used)      (transport, TerminalSession, TerminalView)
```

Quick Connect is unchanged and needs no database; its dialog gained **Save As...**, which opens the session editor
pre-filled (via `SessionLauncher::fromSshConfig`) and, after a successful save, connects the saved session.
CLI: `securet --session <name|id>`; `ssh://` URIs keep working. Startup honours the `startup_behavior` setting.

## Validation (`sessions/Validation.*`)

UI-independent, shared by the editor, CLI and tests: required/valid host, port, user name, TERM, auth requirements,
key path (a missing key file or working directory is a *warning* because it may exist later/elsewhere), name rules
(unique per folder, case-insensitive), folder parent existence and cycle prevention (domain check + DB trigger).
Errors block saving; warnings ask for confirmation.

## Editing behaviour

Dirty tracking with a confirmation on Cancel/close, validation before save, delete confirmation, and a
SSH/local-specific page set so no unsupported option is shown. Not persisted because the engine/UI does not support
it yet: startup command, terminal dimensions, cursor style/blink, custom colours. These arrive with their features.

## Behaviour change

Profiles default to 100,000 scrollback lines (previously a fixed 1,000,000 for every tab). Edit the "Default"
profile (Sessions > Terminal Profiles) to raise it.

## Phase 5: launching into the workspace

`SessionLauncher::prepare` is now called by `WorkspaceController` when a pane starts (and again on manual Reconnect). The Sessions dock offers Open (new tab), Open in Current Pane and Open in New Pane; Quick Connect has an "Open in" selector. Pane titles come from the saved session name; renaming a tab never changes it. Workspace layout is stored in the same database (`workspace_state`, schema v2); see [workspace/persistence.md](../workspace/persistence.md).


## Phase 6: SFTP start directory

Schema v3 adds `sftp_start_path` (optional, SSH sessions only, validated as an absolute remote path). The Sessions dock offers Open SFTP for SSH sessions only.

## Phase 7: forwarding and jump hosts

Schema v4 adds ordered jump-hop configuration, forwarding rules and the forwarding autostart setting. These are saved
configuration only; live listeners/channels and runtime state are not persisted. The Sessions dock offers OpenSSH
configuration import. The forwarding dock manages local, remote and dynamic rules independently of workspace panes.
See [forwarding architecture](../forwarding/architecture.md), [import behavior](../forwarding/config-import.md) and
[migration details](../storage/migrations.md).

## Phase 9: reconnect policy

Schema v7 adds the per-session reconnect mode (off / ask / automatic) and attempt cap for SSH sessions. Existing sessions
migrate to "off". The setting applies to the session's terminal panes, SFTP browsers and forwarding connection; see
[ssh/reconnect.md](../ssh/reconnect.md). Schema v8 adds the agent-forwarding opt-in (off for every existing and every
imported session; see [ssh/agent.md](../ssh/agent.md)).

Schema v9 adds the SSH startup command, logon actions and (per profile) highlighting rules and the links switch; SSH
environment variables use the existing `session_environment` table. See [logon.md](logon.md) and
[productivity/highlighting-links.md](../productivity/highlighting-links.md).

## Phase 10: Telnet, serial and raw TCP sessions

Schema v10 rebuilds `sessions` (wider protocol CHECK, foreign keys off during the rebuild) and adds `telnet_settings`,
`raw_settings` and `serial_settings`. The session editor has a Connection page per protocol and the Logon tab for every
connection type (startup command and environment stay SSH-only); Quick Connect has a protocol selector (SSH, Telnet,
Raw TCP, Serial) with Save As; the Sessions dock and menu create each type; export/import is format version 2;
`--session` and workspace restore need nothing protocol-specific because a pane stores only the saved session id.

| Setting | Telnet | Raw TCP | Serial |
|---|---|---|---|
| Endpoint | host, port 23 | host, port (required) | COM1-COM256, baud, data bits, parity, stop bits, flow control, DTR/RTS |
| Line handling | RFC 854 (Enter = CR LF) | local echo, Enter = CR / CR LF / LF, received LF as CR LF | same as raw TCP |
| Encryption | none (shown in the editor, Quick Connect and the pane) | none | not a network link |
| Saved secret | optional, only for "saved secret" logon steps; never handed to the transport | same | same |
| Reconnect | off / ask / automatic | same | same (for a re-plugged USB adapter) |

`logonActionsOf()`, `reconnectPolicyOf()`, `isUnencrypted()` and `endpointOf()` (`sessions/Model.h`) give the workspace
controller protocol-independent views. A saved secret does not survive a change of protocol (an SSH password must not
become a Telnet logon secret sent in clear text). Validation warns when a saved-secret step would run over Telnet or raw
TCP. Serial port names are restricted to `COM<n>` so a session or an import can never name another device.

A remote close is classified by the stream transport: within 2 s of the user's own input (exit, logout, Ctrl+D) it is a
normal end; at any other moment it is unexpected and follows the reconnect policy. Network errors are retried, "port in
use" and invalid serial settings are not.


## Phase 15: tab colour

Schema v15 adds `database_identity` ([credentials](../security/credentials.md)). Schema v14 adds `credential_sets`, `sessions.credential_set_id` and `session_defaults`
([session-manager.md](session-manager.md)); of these an export contains only the name of a session's credential set. Schema v13 adds `workspace_snapshots`, `auto_start` and `recent_targets` ([workspace/startup.md](../workspace/startup.md)); none
of them is exported. Schema v12 adds `sessions.tab_color`, one of eight names or empty ([workspace/windows.md](../workspace/windows.md)). Export
format 4 carries it.

## Phase 10: macros and buttons

Schema v11 adds `macros`, `macro_steps` and `macro_buttons`; export/import is format version 3 (1 and 2 still read).
Macros are global; a button is global or belongs to one saved session and is deleted with it. A "send saved password"
step sends the saved secret of the pane's own saved session, so a macro carries no secret and no credential reference.
See [macros.md](macros.md).

File transfers (X/Y/ZMODEM) store nothing in the session database; the "offer ZMODEM transfers automatically" switch is a
`settings.ini` value (`transfers/zmodemAutoDetect`). See [protocols/xfer.md](../protocols/xfer.md).
