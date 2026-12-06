# Productivity validation

The `test_terminal_search` suite covers ANSI-styled ASCII, case and whole-word options, forward/backward and wrap behavior, soft-wrapped Unicode cell positions, visible-screen bounds, and no-match behavior. It is an offscreen unit test, not an interactive GUI test.

The recorder test covers raw byte capture at the `TerminalSession` input boundary, pause/resume, size rotation, invalid arguments, and open failure. It does not simulate sustained disk saturation or shutdown during a full 8 MiB queue. The Phase 8 targets for 1M-line search, 10/50 simultaneous terminals, 10/50 MB/s logging throughput, broadcast latency, and GUI-event-loop gaps have not been measured. Do not interpret a successful build or unit suite as evidence for those performance targets. Existing Unicode and resize-reflow limitations are documented in the architecture guide.

The saved-session tree supports persisted favorites and a Recent scope derived from `last_used_at`. Recent is bounded to the 50 most recently used saved sessions; it stores no authentication data. Migration 5 adds the favorite flag with a false default for older databases.
