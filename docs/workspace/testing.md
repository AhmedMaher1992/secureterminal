# Workspace tests, validation and performance

## Automated tests

* `test_workspace_model` (29, pure model + JSON): tab/pane lifecycle, id non-reuse, reordering, horizontal/vertical/nested/deep
  splits, pane limit, collapse on close, deterministic focus, ratio clamping, rename, snapshots, JSON round trip, malformed /
  oversized / too-deep / out-of-range input, secret-free output.
* `test_workspace_ui` (35, offscreen Qt): controller + widgets + main window. Tabs, moves (model and tab-bar drags), nested
  splitters mirroring the model, pane close/collapse, focus, real mouse drags on splitter handles updating ratios, launch
  placements, Quick Connect staying unsaved, a saved session opened twice = two independent connections, edit/close
  isolation, missing session, real ConPTY shells, **input routing** (real key events; three terminals, no leakage),
  **output isolation** (also for hidden tabs), **resize routing** (only the resized terminal's transport changes),
  failure + manual reconnect + reconnect after the saved session was deleted, **connection queue** (5 SSH launches
  against a silent listener, limit 2), persistence round trip, deleted-session handling (Remove/Keep/Rebind), malformed stored
  workspace left untouched, no secrets in stored JSON, reopen closed tab, rename not touching the saved session, 25
  create/split/close cycles with no stale frames, repeated real-shell cycles, shutdown idempotence and rejecting launches, 50 tabs
  with splits, shortcut collision checks, `MainWindow` actions including a real shell split/close/exit.
* `test_migrations` gained a v1 → v2 upgrade test (data kept, backup taken).

SSH is exercised without a server by using a closed port (fast failure), a silent TCP listener (connection stays pending)
and the existing Phase 3 suites; there is no multi-server SSH test here (no multi-host test server).

## `test_ssh_realworld`

Phase 4 reported a 1200 s timeout. Cause (Phase 5 investigation): Git for Windows' MSYS sshd accepts the login and allocates a
PTY, but the login shell never executes typed commands; the test then waited 30 s per `login()` in ~12 tests (and the
fixture left orphaned MSYS `bash.exe` processes holding ctest's pipe). The Windows `ssh.exe -tt` client behaves the same
against the same server (the remote `echo` command works, an interactive shell hangs) so it is not our client, not a Phase 4
or 5 regression (SSH code is unchanged), but a server-environment limitation of the same family as Phase 3's PTY
problems. Changes: the fixture now puts sshd in a kill-on-close job object, and `initTestCase` runs a 15 s responsiveness probe and
**skips** the whole suite with the evidence instead of timing out. The test is therefore **skipped, not passed**: ctest still
shows "Passed" for a QtTest skip (stdout is not captured by this harness), so read the test's own log. The vim/less/nano checks
remain unvalidated.

## Performance (Release, `bench_workspace`, one run each, this machine)

Loopback terminals (no process):

| tabs | panes | create/tab ms | split ms | switch ms | idle CPU | close/pane ms | WS MiB | private MiB |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 1 | 2 | 14.1* | 1.7 | 0.01 | 0.00 % | 0.32 | 22.5 | 7.1 |
| 10 | 12 | 0.59 | 1.5 | 2.2 | 0.00 % | 0.15 | 24.1 | 8.6 |
| 25 | 30 | 1.1 | 0.95 | 2.5 | 0.00 % | 0.24 | 27.0 | 11.5 |
| 50 | 60 | 1.5 | 1.1 | 3.0 | 0.00 % | 0.29 | 31.2 | 15.8 |

Real `cmd.exe` shells through ConPTY (the app process only; the shells' own processes are not included):

| tabs | panes | create/tab ms | split ms | switch ms | idle CPU | close/pane ms | WS MiB | private MiB |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 1 | 2 | 269* | 1.2 | 0.05 | 0.00 % | 40 | 22.5 | 7.5 |
| 10 | 12 | 0.64 | 0.9 | 2.2 | 0.00 % | 66 | 25.5 | 10.5 |
| 25 | 30 | 0.94 | 1.1 | 3.0 | 0.00 % | 30 | 30.8 | 16.0 |
| 50 | 60 | 1.4 | 1.5 | 4.5 | 0.00 % | 2.9 | 38.3 | 23.9 |

\* first-use warm-up. Creation is asynchronous for shells (a ConPTY process takes about 4 s to start in this environment,
as in Phase 2, but the GUI thread does not wait). Close for shells is dominated by process-tree teardown. About 0.12-0.3 MiB
of working set per terminal for idle terminals (scrollback allocates on use).
Caveats: the 50-tab shell row was taken while many shells were still starting, so its close figure is not representative;
idle CPU was measured for the app process only over 5 s, with nothing printing; switching cost is the tab switch plus
one event-loop turn and grows with tab count because each page re-shows; there is no measurement of busy output across
many tabs beyond the Phase 1 benchmarks, which are untouched (the view/renderer were not changed).
# Productivity coverage status

`test_terminal_search` provides offscreen correctness coverage and includes a 100k-line Release scan timing case (296 ms on the recorded Windows/MSVC build). This is not real interactive Windows GUI validation. Clipboard confirmation and search focus restoration still require interactive GUI validation; 1M-line, multi-terminal, logging, and broadcast performance have not been measured.
