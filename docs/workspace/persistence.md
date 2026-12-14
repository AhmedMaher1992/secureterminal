# Workspace persistence and restoration

Stored in the **same** SQLite database (migration 2, table `workspace_state`, one row, JSON text, written through
`SessionManager::saveWorkspaceState`). No second database.

## What is stored

Since 1.1 the format is version 2: a list of windows, each with position, *always on top* and its tabs; version 1 is read as
one window ([windows.md](windows.md)). Per tab: optional custom title, active leaf index, layout tree. Per split: direction and ratio. Per pane one of
`saved` (saved-session UUID + title), `local` (shell spec, e.g. `cmd`, `""` = configured default + title). Version field `2`.

**Never stored:** passwords, passphrases, key material, scrollback, process/connection state, runtime ids, **Quick Connect
(unsaved) panes** - they cannot be re-created without secrets/typed input, so they are dropped from the snapshot (their split is
collapsed). A test asserts no secret text, `password`, `status` or `scrollback` appears in the JSON.

When it is saved: on a 1.5 s debounce after structural changes (tab/pane created/closed, tab moved/renamed, focus change,
splitter drag) and always at shutdown. Saving failures are logged, never fatal.

## Startup behaviour

Setting `startup_behavior` (Sessions > Startup): `local-shell` (default), `none` (empty workspace),
`restore-workspace`. Priority: an explicit `--session` / `ssh://` / `--shell` always wins; restoring falls back to the normal
start when nothing is restorable.

## Restoration

1. Parse and validate (`workspaceFromJson`): size ≤ 1 MiB, depth ≤ 32, ≤ 64 panes/tab, ≤ 256 tabs, known types, ratios clamped.
   Anything malformed → restoration **skipped**, a log line and a status message, the stored text is left untouched
   (it is overwritten by the next normal save).
2. Panes whose saved session no longer exists: one dialog per missing session - **Remove** (pane dropped, split collapsed),
   **Open editor** (create a session; the pane is re-bound to it), **Cancel** (keep an empty pane that shows
   "The saved session no longer exists"). Never silently substituted.
3. Tabs and panes are created immediately (Idle) so the layout appears at once; the **launches** are staggered one per
   event-loop tick, and SSH launches additionally obey the concurrency limit (others show "Waiting to connect").
4. Nothing resumes an old process: restore = relaunch from the saved configuration.

Closed-tab history (Reopen Closed Tab) uses the same snapshot code, keeps the last 10 in memory only.
