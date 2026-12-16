# Schema and migrations

Authoritative DDL: `src/sessions/Schema.cpp` (migration 1). Identity is a UUID v4 string (`id`); SQLite rowids are
never exposed.

| Table | Purpose / key constraints |
|---|---|
| `schema_version` | applied migrations (version, name, applied_at) |
| `folders` | `parent_id` FK (RESTRICT), unique name per parent (NOCASE, root = `COALESCE(parent,'')`), cycle-prevention trigger |
| `terminal_profiles` | font family/size, scrollback, copy-on-select, colour scheme (only what the engine/view supports); seeded "Default" |
| `credentials` | `ref` (opaque UUID), `kind` (password / passphrase), created_at - **no secret** |
| `sessions` | common fields; `folder_id` SET NULL, `profile_id` RESTRICT, `credential_ref` FK; unique name per folder |
| `ssh_settings` | 1:1 with `sessions` (CASCADE): host, port, user, auth, key path, host-key policy, TERM, timeout, keepalive; v3 adds `sftp_start_path`, v4 adds `forwarding_autostart`, v7 adds `reconnect_mode` (off/ask/automatic, default off) and `reconnect_max_attempts` (1-100, default 8), v8 adds `forward_agent` (0/1, default 0), v9 adds `startup_command` |
| `local_settings` | 1:1 with `sessions` (CASCADE): shell kind, executable, working directory mode/path |
| `session_environment` | environment overrides of a local session (CASCADE) |
| `application_settings` | key/value global settings (default profile, default local shell, startup behaviour) |
| `forwarding_rules` (v4) | Saved local, remote and dynamic rule configuration; runtime state and secrets are excluded |
| `jump_hops` (v4) | Ordered per-session ProxyJump chain; hop credentials remain references into the credential store |
| `logon_actions` (v9) | Ordered expect/send steps per SSH session; `send_kind` 'secret' rows hold no text (CHECK) |
| `highlight_rules` (v9) | Ordered keyword-highlighting rules per terminal profile; `terminal_profiles.links_enabled` (v9) |
| `session_environment` | Also holds SSH sessions' environment since v9 (same table, rows of the session) |
| `sessions` (v10, rebuilt) | `protocol` CHECK widened to `'local', 'ssh', 'telnet', 'serial', 'raw'` |
| `telnet_settings` (v10) | Host, port, TTYPE answer, connect timeout, reconnect mode and attempts per Telnet session |
| `raw_settings` (v10) | Host, port, connect timeout, local echo, what Enter sends, LF to CR LF, reconnect per raw TCP session |
| `serial_settings` (v10) | `port_name` (COM1-COM256 only, validated in code), baud rate (50-4,000,000), data bits (5-8), parity, stop bits, flow control, DTR/RTS at open, local echo, newline mapping, reconnect |
| `logon_actions` | Since v10 also used by Telnet, raw TCP and serial sessions (it keys on the session, not on `ssh_settings`) |
| `macros` (v11) | Name (unique, NOCASE), description; configuration only |
| `macro_steps` (v11) | Ordered steps (CASCADE with the macro); `kind` in text/key/wait/pause/credential/stop; credential, pause and stop rows hold no text (CHECK) |
| `sessions` (v16, v18) | v16 adds the send delays (`send_char_delay_ms`, `send_line_delay_ms`, `send_prompt`, `send_prompt_regex`, `send_prompt_timeout_ms`), v18 `anti_idle_enabled`, `anti_idle_seconds`, `anti_idle_text`; every one with a CHECK and a default that changes nothing |
| `command_folders` (v17) | Name (unique, NOCASE), order. The folder *Button Bar* has a fixed id |
| `commands` (v17; `macro_buttons` in v11 to v16) | Folder (CASCADE), target `active`, `choose`, `window` or `all`, label, optional `session_id` (CASCADE), action `macro` (with `macro_id`, CASCADE) or `text` (with `send_text`), CHECK that exactly one applies; sort order |

Indexes: `folders(parent_id)`, `sessions(folder_id)`, `sessions(modified_at)`, `sessions(last_used_at)`,
`sessions(credential_ref)`, `sessions(profile_id)`, plus unique name indexes for folders, sessions and profiles. `loadAll` is four batched queries, never one per node.

Future features get their own tables in later migrations, referencing `sessions(id)`. No JSON blob and no placeholder columns exist for them.

## Migration mechanism (`src/storage/Migrations.*`)

* `Migration{version, name, apply}`: a list with consecutive versions starting at 1.
* Every step runs in its own transaction together with its `schema_version` row; a failure rolls that step back.
* `application_id` is `0x53545452`; a non-empty database without it, with a newer version than the code knows, or
  with a gap in `schema_version` is **refused** (`IncompatibleSchema`), never altered.
* Before upgrading a non-empty database a consistent backup `<db>.bak-v<N>-<stamp>` is written (last 3 kept).
* `Migration::rebuildsReferencedTable` (v10): SQLite cannot widen a CHECK in place, and `sessions` is referenced by
  seven tables with `ON DELETE CASCADE`, so dropping it inside the transaction would delete their rows. Such a step runs
  with `PRAGMA foreign_keys = OFF` around its transaction (SQLite's documented rebuild procedure), must pass
  `PRAGMA foreign_key_check` before it commits, and enforcement is switched back on however the step ends.
* Tests: `test_migrations` (fresh create, step-by-step upgrade, failure rollback, newer/foreign/gapped refusal,
  backups and pruning) and `test_storage`.

Adding a migration: append a `Migration` with the next version; never edit an applied one.
