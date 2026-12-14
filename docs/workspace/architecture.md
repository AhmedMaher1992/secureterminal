# Workspace architecture (Phase 5)

Phase 15 added several windows over one workspace, moving and cloning: [windows.md](windows.md).

```
MainWindow            builds UI, binds QActions (ShortcutRegistry) to controller calls, shows status
   |
WorkspaceView         renders the model: QTabWidget -> page -> nested QSplitter -> PaneFrame -> TerminalView
   |  (signals only)
WorkspaceController   owns the model AND every ActiveTerminal; placement, close, reconnect, queue, restore, shutdown
   |
Workspace             pure model (src/workspace, no Qt widgets): tabs, split trees, active ids, snapshots
   |
ActiveTerminal        owns TerminalSession + transport + TerminalView; derives PaneStatus from the transport
   |
LocalShellTransport / SshTransport   (unchanged Phase 2 / 3 classes)
```

## Four distinct concepts

| Concept | Class | Lifetime |
|---|---|---|
| Saved session | `sessions::SavedSession` | persistent (SQLite) |
| Launch plan | `sessions::LaunchPlan` | one launch, a snapshot, moves its secrets into the transport |
| Active terminal | `ui::ActiveTerminal` | one pane's runtime session |
| Workspace | `workspace::Workspace` | the arrangement of panes |

A saved session opened twice gives two panes, two `ActiveTerminal`s, two transports. Editing or deleting the saved session
does not touch them; the next launch or **Reconnect** re-reads it.

## Model (`src/workspace/WorkspaceModel.*`)

`Workspace` holds an ordered list of `Tab`s and a pane table. Each `Tab` has a binary layout tree:

```
LayoutNode  = Leaf(pane id)  |  Split(direction, ratio, first, second)
```

Any nesting is representable (`A over (B | C)` is `Split(H, A, Split(V, B, C))`). Rules enforced by the model and checked
by `Workspace::validate()` in tests: every split has exactly two children; every leaf is one existing pane that belongs
to that tab; the active pane is a leaf of its tab; ratios are inside [0.05, 0.95] (the only size data in the model, never
pixels); at most 64 panes per tab. Closing a pane replaces its parent split by the sibling subtree (so empty or
single-child splits cannot exist); closing the last pane closes the tab. Ids are runtime-only, increasing and never
reused, so a stale id cannot alias a new object.

"Horizontal" means a horizontal divider: the new pane goes **below**. "Vertical": the new pane goes to the **right**.

Replacement focus is deterministic: after closing the active pane the first leaf of the sibling subtree becomes active;
after closing the active tab the tab that slides into its place (else the last) becomes active.

## Ownership

`WorkspaceController` owns `unordered_map<PaneId, unique_ptr<ActiveTerminal>>`. A pane id is the only reference anywhere
else (model, view frames, queues); lookups go through the controller, so there are no dangling raw pointers. Teardown of
one terminal (`ActiveTerminal::~ActiveTerminal`): view first (detached from the session, deleted), then the transport
(kills the shell tree / joins the SSH worker), then the session. `WorkspaceView` keeps only `QPointer`s to its pages and
frames and never owns terminals; terminal views are **never recreated**, only re-parented into a rebuilt splitter tree
when the layout changes.

## Status

`PaneStatus` = Idle, Queued, Connecting, Authenticating, HostKeyVerification, Connected, Running, Disconnecting,
Disconnected, Failed. It is derived inside `ActiveTerminal` from the existing machines (`SshState` via
`sshStateChanged`, `TransportState` for ConPTY) and from `connectionFailed`/`exited`; the UI never infers it from widget
existence. Tabs show a coloured dot and the status in the tooltip; the status bar shows the active pane's status.
Titles: saved-session name, `user@host` for Quick Connect, shell name for local; OSC title changes update the pane
title (only when the text changed). A tab can carry a runtime `customTitle` (rename); it is never written to the saved
session.

## Launch placement

```
openSaved / openLocal / openSsh / openLoopback (…, Placement)
  Placement::NewTab       new tab (default)
  Placement::CurrentPane  active pane's terminal is replaced (old one destroyed, pane id kept)
  Placement::NewPane      split the active pane; new pane becomes active
```

The UI never constructs transports. Sessions dock: double-click/Open = new tab; context menu has *Open in Current Pane* and
*Open in New Pane*. Quick Connect has an "Open in" selector. `Pane > Split` creates a new pane running the configured
default shell (predictable, no dialog).

## Connection concurrency policy

`LaunchPolicy.maxConcurrentConnects` (default 4) limits SSH connection attempts in flight (statuses Connecting,
Authenticating, HostKeyVerification). Further SSH launches get status **Queued** and start FIFO as slots free up
(slot freed by success, failure, or closing the pane). Local shells are not queued. This is a policy object, not a job
scheduler. Restoration additionally launches one pane per event-loop tick (`restoreIntervalMs`).

## Reconnect

`reconnect(pane)`: destroy the old `ActiveTerminal` (non-blocking stop), create a fresh one in the same pane, run the normal
launch path (saved session re-read; secret re-fetched from the credential store; a deleted session shows
"The saved session no longer exists"). Quick Connect panes keep only the unsaved SSH config (no secrets) and prompt again
(Phase 3 prompts). Automatic reconnect (Phase 9, per saved session) is different: it keeps the terminal and starts a new
SSH connection in it, through the connect queue; see [ssh/reconnect.md](../ssh/reconnect.md). The pane frame shows its
countdown bar above the terminal.

## Shutdown

`MainWindow::closeEvent`: save layout → `shutdown()` (reject launches, drop queues, `requestShutdown()` on every terminal:
`LocalShellTransport::kill()`, `SshTransport::close()`; none blocks) → `destroyAllTerminals()` (destructors join workers
exactly as in Phase 2/3; a pending host-key/password prompt is released by the Phase 3 stop token). Closing a tab does the
same for its panes.

## Failure behaviour

Failed/ended panes stay visible with a message inside the terminal, a red/grey tab dot, and can be closed, reconnected, or
(for ended sessions) closed with Ctrl+W. Other tabs are never touched. A local shell that exits with code 0 closes its pane
(Windows Terminal behaviour); non-zero keeps it with the exit code.

See also: [shortcuts](shortcuts.md), [persistence](persistence.md), [testing and performance](testing.md).
