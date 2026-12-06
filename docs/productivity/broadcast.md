# Synchronized input

# Synchronized input

Use the **Broadcast Input** menu to choose Disabled, Active Pane, Selected Panes, or Entire Workspace. The first activation in an app run shows a warning. **Don't ask again** persists a preference to skip future warnings. While active, a red status banner names the mode. The command palette can toggle broadcast between Disabled and Entire Workspace.

Keyboard chords and paste text route from `TerminalView` through `WorkspaceController`; mouse reporting and focus events are not broadcast. Input is sent once per eligible target in the current order, and each target applies its own bracketed-paste mode. Disconnected or closed targets are skipped. Selected mode always includes the source pane to avoid typing into a hidden set while the focused pane receives nothing.

Measured delivery to 10 panes (Phase 8b, `bench_productivity`): median 0.004 ms, p99 0.039 ms until every transport has
the keystroke; p99 7.9 ms until all ten terminals have parsed the echo. See [testing.md](testing.md).

Before broadcasting, the controller checks the visible cursor line of every target for password, passphrase, verification-code, and one-time-code prompts. If any target appears to be asking for a secret, that input goes only to the source terminal and broadcast is suspended for that event. This is a heuristic and can miss prompts or produce false matches; never rely on it as a secret detector. Broadcast can send destructive commands to several machines at once. Review the banner and target selection before typing.
