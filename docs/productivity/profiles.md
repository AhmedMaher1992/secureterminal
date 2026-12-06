# Terminal profiles

**Sessions → Profiles** edits terminal profiles; every saved session uses its own profile or the default one. Profiles
offer only settings the engine and view actually honour.

| Tab | Setting | Effect |
|---|---|---|
| Appearance | Font family and size | `TerminalFont` (empty family: the best installed monospace font) |
| | Colours | Dark, Light, Solarized Dark, Solarized Light (Ethan Schoonover's palette, standard ANSI mapping), High Contrast, Custom |
| | Custom colours | 20 colours: foreground, background, cursor, selection, ANSI 0-15 (colours 16-255 stay the xterm cube). Switching to Custom starts from the colours shown before. The palette is kept when another scheme is chosen. |
| | Cursor | Block, Underline or Bar, blinking or steady. This is the profile's default: programs may still change it with DECSCUSR, and DECSCUSR 0 and a terminal reset (RIS) return to it. |
| Terminal | Scrollback | 0-10,000,000 lines |
| | Copy on select | selection is copied to the clipboard |
| | Bell | Visual (a 150 ms translucent flash), Audible (the system sound) or Ignore. Bells are rate-limited to one per 200 ms, so a program printing BEL in a loop cannot flood the desktop. |
| | Terminal type | `xterm-256color` (default), `xterm`, `vt220`, `vt100`: what is announced as TERM. All are subsets of what the engine implements. Applied to local shells (TERM in the child environment unless the session's own environment sets TERM) and to Quick Connect SSH. Saved SSH sessions keep their own terminal-type field. |
| Logging | Automatic logging | start terminal logging when the connection opens (a warning must be confirmed when enabling it) |
| | Format | Raw or plain-text transcript; timestamps for plain text |
| | Folder, file name | default `Documents\SecureTerminalLogs`, template `%S_%Y%M%D-%h%m%s.log` (see [logging.md](logging.md)) |

## Storage

Migration 6 rebuilds `terminal_profiles`, because SQLite cannot widen the colour-scheme CHECK constraint in place. Inside
the migration transaction foreign keys stay enforced, so dropping the old table would set every `sessions.profile_id`
to NULL (`ON DELETE SET NULL`); the migration saves the assignments in a temporary table first and restores them. New
columns get CHECK constraints for every enumerated value and length limits; defaults reproduce the previous behaviour
except the bell, which now flashes (it was silently ignored before). Validation additionally requires a parseable
custom palette for the Custom scheme and a log file template that is a plain file name (no `\ / : * ? " < > |`).

Tests: `test_migrations version6KeepsProfileAssignmentsAndAddsDefaults`, `test_sessions extendedProfileSettings*`,
`test_terminal profileDefaultCursorStyle`, `test_profiles_ui` (schemes, custom palette, cursor and bell reaching the
engine and view, bell rate limit, automatic logging, the dialog round-tripping every setting and refusing an invalid
template).
