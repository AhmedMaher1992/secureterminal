# SecureTerminal

A native, high-performance terminal and SSH client for Windows 10/11 x64 (C++20, Qt 6), inspired by SecureCRT.
Linux/macOS are future targets.

**Status: Phase 7 complete and validated on Windows/MSVC.** The app is a tabbed terminal that runs local shells (ConPTY) and SSH sessions on the same terminal engine. Local shells: cmd, Windows PowerShell
and PowerShell (pwsh, when installed) through the Windows pseudoconsole, on top of a transport-independent
terminal engine (VT/ANSI parser, UTF-8/wide/combining characters, 256-color and TrueColor,
scrollback up to 1,000,000+ lines, selection, keyboard and mouse encoding). A loopback demo tab remains for
engine testing.

Documentation: [docs/architecture.md](docs/architecture.md), [docs/windows/conpty.md](docs/windows/conpty.md), [docs/ssh/architecture.md](docs/ssh/architecture.md) (SSH design, host keys, security review), [docs/ssh/building.md](docs/ssh/building.md), [docs/ssh/testing.md](docs/ssh/testing.md),
[docs/terminal-engine.md](docs/terminal-engine.md),
[docs/performance.md](docs/performance.md), [docs/decisions.md](docs/decisions.md) (technology decisions, SSH
library choice) and [docs/threading.md](docs/threading.md).

### SSH

File -> Quick Connect (Ctrl+Shift+Q) takes host, port, user and authentication (automatic, password, key file, keyboard-interactive, agent).
Command line: `securet ssh://user@host[:port]` (`--ssh-key <file>`, `--ssh-record <file>` for raw-output diagnostics).
Unknown host keys always ask for confirmation, changed keys are rejected by default, and passwords/passphrases are never stored or logged.
libssh is optional at build time: see [docs/ssh/building.md](docs/ssh/building.md).

### Local shells

File → New Local Terminal lists the installed shells; Ctrl+Shift+T opens the default one. Command line:
`securet --shell cmd|powershell|pwsh|<path> --cwd <dir>`; `--loopback` opens the demo tab. A shell that exits
with code 0 closes its tab; otherwise the exit code is shown in the terminal.

## Requirements

* A C++20 compiler: MSVC 19.3x+ (VS 2022 Build Tools or a user-level MSVC), or GCC 11+/Clang 15+ on other platforms
* CMake >= 3.25 and Ninja
* Qt 6.5+ (Core, Gui, Widgets, Test)

## Build (Windows, from a shell where the MSVC environment is loaded)

Open "x64 Native Tools Command Prompt for VS 2022" (or run your `vcvars64.bat` / equivalent setup script), then:

```bat
set QT_ROOT=C:\Qt\6.8.3\msvc2022_64
cmake --preset default
cmake --build --preset debug
cmake --build --preset release
ctest --preset debug
ctest --preset release
```

`cmake --preset default` uses *Ninja Multi-Config*: Debug and Release share one `build/` directory.
The post-build step runs `windeployqt`, so the executable runs straight from the build tree.

Run:

```bat
build\src\Debug\securet.exe
build\src\Release\securet.exe --smoke-test   :: shows the window and exits (used for verification)
build\src\Release\securet.exe --demo colors --grab shot.png   :: render a demo to a PNG and exit
build\src\Release\securet.exe --large-output 1000000          :: stream 1,000,000 lines through the terminal
```

Demos (also in the **Demo** menu): `hello`, `colors`, `cursor`, `unicode`, `alt-enter`, `alt-exit`, `reset`; combine
with commas (`--demo hello,alt-enter`). The Demo menu also has large-output generators (100,000 and 1,000,000 lines)
and a full-screen rewrite stress mode that shows paints per second.

### Using the terminal view

| Action | Keys / mouse |
|---|---|
| Type | Keys are echoed by the loopback transport (arrows show as `^[[A`, Ctrl+C as `^C`) |
| Select | Drag; double-click = word; triple-click = line; Alt+drag = rectangle; Shift+click extends |
| Copy / paste / select all | Ctrl+Shift+C or Ctrl+Insert / Ctrl+Shift+V or Shift+Insert / Ctrl+Shift+A (Edit menu, context menu) |
| Scroll history | Mouse wheel, scrollbar, Shift+PageUp/PageDown, Shift+Home/End; typing returns to the bottom |
| Zoom | Ctrl+Plus / Ctrl+Minus / Ctrl+0, or Ctrl+wheel |
| Mouse reporting | Applications that enable it receive clicks and wheel events; hold Shift to select instead |

Useful CMake options: `-DST_WARNINGS_AS_ERRORS=ON`, `-DST_ENABLE_ASAN=ON` (or `--preset asan`),
`-DST_ENABLE_UBSAN=ON` (GCC/Clang), `-DST_ENABLE_LIBFUZZER=ON` (Clang), `-DST_BUILD_TESTS=OFF`.

## Tests and benchmarks

`ctest --preset debug` runs all tests: parser, terminal behavior, Unicode, alternate screen, scrollback, resize,
selection, input encoding, a corpus of bash/PowerShell/vim/less/top/htop/tmux/nano sequences, deterministic fuzzing,
session/transport glue, key mapping, pixel-level renderer tests and the view (simulated keyboard and mouse).
Qt-layer tests run on Qt's `offscreen` platform. The benchmark:

```bat
build\tests\performance\Release\bench_terminal.exe [--quick] [--only=ABCDEFG]
```

Results and methodology: [docs/performance.md](docs/performance.md). Session persistence baseline:
[docs/storage/performance.md](docs/storage/performance.md) (`bench_sessions.exe`). The local-shell benchmark
(`bench_localshell.exe [--quick]`) runs real `cmd.exe` through ConPTY; baseline in
[docs/windows/conpty.md](docs/windows/conpty.md).

## Saved sessions (Phase 4)

The **Sessions** dock (View via Sessions menu) shows a folder tree of saved SSH and local-shell sessions stored in
SQLite (`<data>/sessions.db`). Create/edit/duplicate/move/delete from the toolbar or context menu, double-click to
connect. Passwords and key passphrases are optional and are kept only in Windows Credential Manager. Quick Connect
still works without saving and has a **Save As...** button. `securet --session <name|id>` opens a saved session.
See [docs/sessions/sessions.md](docs/sessions/sessions.md). OpenSSH configuration import is supported; general session import/export is not.

## Workspace (Phase 5)

Tabs, nested split panes, per-pane status dots, tab context menu (new/close/close others/close to right/reconnect/rename), reopen closed tab, manual reconnect, SSH connection queueing, and optional restore of the previous layout (Sessions > Startup). Shortcuts and design: [docs/workspace/](docs/workspace/architecture.md). Key chords: Ctrl+Shift+T new tab, Ctrl+Tab / Ctrl+Shift+Tab switch, Ctrl+Shift+D / Ctrl+Shift+H split right / below, F6 next pane, Ctrl+Shift+X close pane. Plain Ctrl+letters always reach the terminal.

## SFTP (Phase 6)

Open SFTP from a saved SSH session (Sessions dock / Sessions menu), the Tab menu or Quick Connect. A browser opens in the bottom SFTP dock with its own SSH connection (same host-key policy and credentials), async directory browsing, local sorting, upload/download of files and folders, mkdir/rename/delete/chmod, bounded concurrent transfers with progress and real cancellation. Not yet: drag-and-drop, remote editing or resume. See [docs/sftp/](docs/sftp/architecture.md).

## SSH forwarding and OpenSSH import (Phase 7)

Saved SSH sessions support local TCP forwarding, remote TCP forwarding and local SOCKS5 dynamic forwarding, plus ordered ProxyJump chains. Forwarding runs in its own worker and can run without a terminal pane. Local listeners bind to loopback by default; imported rules are disabled until explicitly enabled. File > Import opens an OpenSSH config import flow; it never executes `ProxyCommand`, `LocalCommand` or `Match exec`. See [forwarding docs](docs/forwarding/architecture.md), [config import](docs/forwarding/config-import.md) and [jump hosts](docs/forwarding/jump-hosts.md).

## Runtime files

Settings, data and logs live in the per-user app directories (`%APPDATA%` / `%LOCALAPPDATA%` on Windows).
Set `SECURETERMINAL_HOME` to put everything under one folder (portable use). Set `SECURETERMINAL_LOG_LEVEL`
(`trace|debug|info|warning|error|critical`) to override the log level. Terminal input is never logged and
password/key material is redacted from log messages.

## Layout

```
cmake/     build helpers (warnings, sanitizers)
docs/      architecture, terminal engine, performance, decisions, threading rules, storage/, security/, sessions/
src/       common (logger), app (settings, main), terminal/core (engine, no Qt), terminal (Qt session,
           transport), ui (+ ui/terminal: view, renderer), security, platform, storage (SQLite), sessions (domain,
           manager, launcher), ssh, sftp, forwarding, sshimport
third_party/ vendored SQLite amalgamation
tests/     unit tests (QtTest + CTest), performance (benchmark), fuzz (libFuzzer entry + replay)
```

## License

MIT, see [LICENSE](LICENSE).
# Phase 8 productivity note

Phase 8 is in progress. Terminal search is available with Ctrl+F; the command palette uses Ctrl+Shift+P; multi-line paste confirmation is enabled by default; raw output logging is available from the Terminal menu; synchronized input is available from the Broadcast Input menu. Tab close-left/close-all actions are available from the tab context menu. Saved sessions now have persisted favorites and a bounded Recent (50) browser scope. Shortcut customization, expanded profiles, plain-text recording, and several requested terminal actions remain unimplemented; see [docs/productivity](docs/productivity/) for current behavior and limitations.
