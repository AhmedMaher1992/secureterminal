# SecureTerminal

A native terminal and SSH client for Windows 10/11 x64, written in C++20 with Qt 6 Widgets and inspired by
SecureCRT. Linux and macOS are future targets; everything outside `src/platform` is written to be portable.

## Status

| Phase | Scope | State |
|---|---|---|
| 0 | Toolchain, logging, settings, process hardening | done |
| 1 | Terminal engine (VT parser, screen, scrollback, selection, input encoding) and Qt view | done |
| 2 | Local shells through ConPTY | done |
| 3 | SSH terminal sessions (libssh 0.11, host-key verification) | done |
| 4 | Saved sessions in SQLite, credentials in Windows Credential Manager | done |
| 5 | Workspace: tabs, split panes, reconnect, layout restore | done |
| 6 | SFTP browser and transfers | done |
| 7 | Port forwarding (local/remote/SOCKS5), ProxyJump chains, OpenSSH config import | done |
| 8 | Productivity: search, palette, shortcuts, profiles, logging, broadcast input | done (8b: Docker SSH validation, measured) |
| 9 | Connection features: flood latency, reconnect, Windows agent and forwarding, logon actions, highlighting, links, SFTP drag-and-drop and resume, export/import, hashed known_hosts | done ([report](docs/phase9-report.md)) |
| 10 | Telnet, raw TCP and serial sessions; X/Y/ZMODEM file transfers in the terminal; macros, recording and the button bar; test logs on disk | done ([report](docs/phase10-report.md)) |
| 11 | Review fixes, application identity and hardening, Options/About/notices, install tree, portable ZIP, per-user MSI, release script with SBOM, CI, user documentation | 1.0.0-rc1 ([report](docs/phase11-report.md)) |
| 12 | rc1 defects, the UI on a real display (gallery, dialog checks), crash records, 60-minute soak, SSH key generation and upload, editing remote files, CFG/CET-hardened libssh | 1.0.0-rc2 ([report](docs/phase12-report.md)) |

Validated on Windows 11 with MSVC 14.44 and Qt 6.8.3. Measured numbers live in [docs/performance.md](docs/performance.md)
and the per-area testing pages; nothing in this README is a performance claim.

## Features

**Terminal engine** (`src/terminal/core`, standard library only): VT500-style parser with streaming UTF-8,
256-colour and TrueColor, wide and combining characters, alternate screen, scroll regions, bracketed paste,
mouse reporting, packed scrollback of 1,000,000+ lines, character/word/line/rectangular selection.
OSC 8 hyperlinks are recorded (Phase 9). Not implemented: grapheme-cluster segmentation, bidi, Arabic shaping, OSC 52
clipboard writes.

**Local shells**: cmd, Windows PowerShell and pwsh (when installed) through the Windows pseudoconsole.
File → New Local Terminal, or Ctrl+Shift+T for the default shell.

**SSH**: Quick Connect (Ctrl+Shift+Q) or `securet ssh://user@host[:port]`; password, key file,
keyboard-interactive and agent authentication. Unknown host keys always ask, changed keys are rejected, and
passwords/passphrases are never stored in SQLite or written to logs. libssh is optional at build time.
Keys can be generated (Ed25519, RSA 3072/4096; Tools > Generate SSH Key) and public keys added to a server's
`~/.ssh/authorized_keys` (append-only) over SFTP ([ssh/keys.md](docs/ssh/keys.md)).

**Saved sessions**: export/import as versioned JSON without secrets ([sessions/portability.md](docs/sessions/portability.md));
a folder tree in the Sessions dock backed by SQLite (`<data>/sessions.db`), with favourites and a
Recent (50) scope. Secrets are optional and live only in Windows Credential Manager. OpenSSH `~/.ssh/config` import
(File → Import) never executes `ProxyCommand`, `LocalCommand` or `Match exec`.

**Workspace**: tabs, nested split panes, status dots, reopen closed tab, manual reconnect, a bounded SSH connect
queue and optional layout restore.

**SFTP**: a browser in the SFTP dock with its own SSH connection, upload/download of files and folders,
mkdir/rename/delete/chmod, bounded concurrent transfers with progress and cancellation, drag-and-drop to and from Explorer, resume of interrupted
file transfers (Phase 9); editing a remote file in a local text editor with every save uploaded and a check for changes
on the server ([sftp/remote-editing.md](docs/sftp/remote-editing.md)).

**Forwarding**: local, remote and SOCKS5 dynamic forwarding per saved session, ordered ProxyJump chains.
Listeners bind to loopback unless configured otherwise; imported rules start disabled.

**Phase 9**: automatic reconnect per session (off / ask / automatic, backoff with jitter, visible countdown) for terminals,
SFTP and forwarding; the Windows OpenSSH agent and Pageant through an in-process bridge, and opt-in agent forwarding;
environment variables, startup command and logon actions (expect/send, saved-secret references, never broadcast);
keyword highlighting per profile; http/https and OSC 8 links opened only on Ctrl+click after confirmation. Details:
[ssh/reconnect.md](docs/ssh/reconnect.md), [ssh/agent.md](docs/ssh/agent.md), [sessions/logon.md](docs/sessions/logon.md),
[productivity/highlighting-links.md](docs/productivity/highlighting-links.md).

**Phase 10**: Telnet (RFC 854 negotiation, TTYPE, NAWS, a permanent "not encrypted" indicator and a question before a
saved password is sent in clear text), raw TCP and serial (COM) sessions with line control
([protocols/telnet.md](docs/protocols/telnet.md), [rawtcp.md](docs/protocols/rawtcp.md),
[serial.md](docs/protocols/serial.md)); XMODEM, YMODEM and ZMODEM transfers over any connection pane, started from the
menu or offered when `sz`/`rz` start, with confirmation of every received file, the SFTP name rules, crash recovery and
ZCOMMAND always refused ([protocols/xfer.md](docs/protocols/xfer.md)); macros as data (send text/key, wait for text or
regex, pause, saved password by reference, stop) with a per-pane runner, a recorder that never captures input at a
password prompt, and a button bar with global and per-session buttons reachable from the command palette
([sessions/macros.md](docs/sessions/macros.md)).

**Productivity (Phase 8)**: find in terminal (Ctrl+F), command palette (Ctrl+Shift+P), customisable keyboard
shortcuts (Edit → Keyboard Shortcuts; terminal keys cannot be taken), terminal profiles (font, Dark/Light/Solarized/High
Contrast/custom colours, cursor shape and blink, bell, terminal type, logging defaults), terminal logging as raw bytes or
a plain-text transcript with optional timestamps and automatic start on connect, multi-line paste confirmation,
synchronized (broadcast) input with a secret-prompt guard, favourites/recent sessions. Details, limits and measured
numbers: [docs/productivity](docs/productivity/).

## Downloads are not signed

Releases (portable ZIP and per-user MSI) are **not code-signed**: SecureTerminal is a non-commercial project. Windows
SmartScreen shows *Windows protected your PC*; choose **More info** and **Run anyway** after checking the file. Verify
every download against `SHA256SUMS.txt` from the same release first (`Get-FileHash <file> -Algorithm SHA256` in
PowerShell). Details: [Getting started](docs/user/getting-started.md) and [SECURITY.md](SECURITY.md).

## Building on Windows

Requirements: MSVC 19.3x+ (VS 2022 or Build Tools), CMake 3.25+, Ninja, Qt 6.5+ (Core, Gui, Widgets, Test) and,
for SSH, libssh 0.11+ built with mbedTLS or OpenSSL ([docs/ssh/building.md](docs/ssh/building.md)).

From a shell with the MSVC environment loaded (`vcvars64.bat` or "x64 Native Tools Command Prompt"); `LIBSSH_ROOT` is
the install folder that `tools\libssh\build-libssh.bat` produces ([docs/ssh/building.md](docs/ssh/building.md)):

```bat
set QT_ROOT=C:\Qt\6.8.3\msvc2022_64
set LIBSSH_ROOT=C:\deps\libssh
cmake --preset default
cmake --build --preset debug
cmake --build --preset release
ctest --preset debug
ctest --preset release
```

Those two environment variables are the only machine-specific input. The presets use *Ninja Multi-Config*
(Debug and Release share `build/`), build try-compile checks in Release and embed debug info (`/Z7`), which avoids
PDB-server mismatches with user-level MSVC installs. Other presets:

| Preset | Purpose |
|---|---|
| `cmake --preset werror` then `cmake --build --preset werror` | warnings as errors, in `build-werror/` |
| `cmake --preset asan` then `cmake --build --preset asan`, `ctest --preset asan` | MSVC AddressSanitizer, in `build-asan/`; the MSVC `bin\Hostx64\x64` directory must be on `PATH` (vcvars does this) |

Without libssh the build still succeeds and the app runs with local shells only (a CMake warning says so).
Other options: `-DST_ENABLE_UBSAN=ON` (GCC/Clang), `-DST_ENABLE_LIBFUZZER=ON` (Clang), `-DST_BUILD_TESTS=OFF`,
`-DST_BUILD_PUBLIC_SSH_SMOKE=ON` (opt-in test against a server you name, see [docs/ssh/testing.md](docs/ssh/testing.md)).

## Running

```bat
build\src\Debug\securet.exe
build\src\Release\securet.exe --shell pwsh --cwd D:\work
build\src\Release\securet.exe ssh://user@host --ssh-key %USERPROFILE%\.ssh\id_ed25519
build\src\Release\securet.exe --session "prod web"
build\src\Release\securet.exe --smoke-test
```

`securet --version` prints the version, commit, Qt version and compiler. Diagnostics: `--diagnostics` shows the Demo
menu and File > New Demo Terminal (hidden otherwise, Phase 11); `--loopback` (echo tab for engine testing),
`--demo hello,colors,...`, `--grab shot.png`, `--large-output N`, `--ssh-record <file>` (raw SSH output for debugging;
may contain anything the server sends).

The post-build step runs `windeployqt`, so the executable runs from the build tree.

## Tests

`ctest --preset debug` runs every unit, integration and UI test (Qt UI tests use the `offscreen` platform).
SSH, SFTP and forwarding tests use a local asyncssh test server (`tests/ssh/test_server.py`) and, when Docker is
running, a real Linux OpenSSH container; tests whose prerequisites are missing are reported as **Skipped** by CTest,
not Passed. See [docs/ssh/testing.md](docs/ssh/testing.md) and [docs/productivity/testing.md](docs/productivity/testing.md).

Every CTest entry runs through `tests/run_test.cmake` (Phase 10). Its complete console output (stdout, stderr, exit code,
crash or timeout reason) is written to `build/Testing/qtest/<test>.console.txt` while it runs, next to QtTest's own
`<test>.txt`. A failed, crashed or hung run is also copied to `build/Testing/qtest-failures/<test>-<time>-<id>/`, which
later runs do not clear. `python tools/stress_test.py --exe <test.exe> --runs 200 --jobs 8 --cpu-load 6 --disk-load 2
--out <dir>` repeats one suite in parallel under load with a log per run.

File-transfer interoperability runs against lrzsz 0.12.20 (built from source in the Docker test image, pinned by
SHA-256) over SSH and Telnet, including 1 GiB in both directions (`test_xfer_docker`). Telnet runs against busybox
telnetd in the same image and a scripted double; serial runs against an in-process double of the Win32 port (no COM
hardware is needed or used).

Benchmarks (Release): `bench_terminal`, `bench_localshell`, `bench_sessions`, `bench_workspace`, `bench_forwarding`
under `build\tests\performance\Release\`.

## Runtime files

Settings, data and logs live in the per-user app directories (`%APPDATA%` / `%LOCALAPPDATA%`); Help > About shows the
exact folders. Tools > Options edits startup behaviour, default shell and profile (session database) and the
`settings.ini` preferences (ZMODEM offers and download folder, button bar, terminal log folder, application log level,
confirmations). Since Phase 11 nothing is written to the Windows registry; preferences that builds before 1.0.0-rc1
kept there are not carried over.
`SECURETERMINAL_HOME` puts everything under one folder; `SECURETERMINAL_AGENT_PIPE` points agent authentication at
another local agent pipe (diagnostics); `SECURETERMINAL_LOG_LEVEL`
(`trace|debug|info|warning|error|critical`) overrides the log level. Terminal input is never logged by the
application logger and secrets are redacted from log messages. Terminal logging (Phase 8) is separate, opt-in and
can capture anything shown on screen.

## Documentation

**Users:** [user guide](docs/user/README.md) (getting started, sessions, SSH keys and agent, SFTP, forwarding,
Telnet/serial/raw TCP, file transfers, macros and buttons, logging, shortcuts, troubleshooting) ·
[SECURITY.md](SECURITY.md) · [CHANGELOG.md](CHANGELOG.md). **Releases:** [packaging](docs/release/packaging.md) ·
[release script, SBOM, signing](docs/release/release.md) · [manual test checklist](docs/release/manual-test-checklist.md).

**Design:** [Architecture](docs/architecture.md) · [Threading](docs/threading.md) · [Decisions and risks](docs/decisions.md) ·
[Terminal engine](docs/terminal-engine.md) · [Performance](docs/performance.md) · [ConPTY](docs/windows/conpty.md) ·
[SSH](docs/ssh/architecture.md) · [Storage](docs/storage/architecture.md) · [Sessions](docs/sessions/sessions.md) ·
[Workspace](docs/workspace/architecture.md) · [SFTP](docs/sftp/architecture.md) ·
[Forwarding](docs/forwarding/architecture.md) · [Productivity](docs/productivity/) ·
[Telnet](docs/protocols/telnet.md) · [Raw TCP](docs/protocols/rawtcp.md) · [Serial](docs/protocols/serial.md) ·
[X/Y/ZMODEM](docs/protocols/xfer.md) · [Macros](docs/sessions/macros.md)

## Layout

```
cmake/        compiler/sanitizer settings
docs/         design, decisions, testing and performance notes
src/          common, app, terminal/core (engine, no Qt), terminal (session), ui, security, platform, storage,
              sessions, workspace, shell, ssh, sftp, forwarding, sshimport, conn (Telnet / raw TCP / serial), xfer
              (X/Y/ZMODEM)
tests/        unit/ (QtTest + CTest), ssh/ (test servers, Docker image), performance/, fuzz/
third_party/  vendored SQLite amalgamation
tools/        dependency build scripts
```

## License

MIT, see [LICENSE](LICENSE).
