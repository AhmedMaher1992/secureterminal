# SecureTerminal

A native terminal and SSH client for Windows 10/11 (x64), written in C++20 with Qt 6 Widgets: local shells, SSH with
SFTP and port forwarding, Telnet, raw TCP and serial connections, tabs and split panes, saved sessions, macros and
X/Y/ZMODEM transfers. Passwords are kept in Windows Credential Manager, never in files or logs.

**Status: `main` is 1.2.0 in development** ([changes](CHANGELOG.md), [what is not verified](#known-limitations), [roadmap](docs/roadmap.md)); the newest
published version is under [releases](https://github.com/AhmedMaher1992/secureterminal/releases). Built and tested on Windows 11 with MSVC 14.44 and Qt 6.8.3.
[CI](.github/workflows/ci.yml) on GitHub's Windows runners (Server 2022 and 2025) builds Debug and Release and runs every suite that needs no
Linux container; the suites against a real Linux OpenSSH server, telnetd and lrzsz run in Docker and only locally,
because GitHub's Windows runners cannot run Linux containers ([Tests](#tests)). Linux and macOS are future targets.

SecureTerminal is an independent open-source project. It is not affiliated with, endorsed by or connected to VanDyke
Software or its SecureCRT product; names of other products are used only to describe compatibility.

![Main window: an SSH session next to a local shell, with the session tree on the left](docs/images/main-window.png)

![SFTP browser with two uploads in progress](docs/images/sftp-browser.png)

![Terminal profile editor](docs/images/profiles.png)

## Features

* **Terminal**: VT500-style emulation with 256 colours and TrueColor, wide and combining characters, alternate screen,
  mouse reporting, bracketed paste, OSC 8 hyperlinks (opened only on Ctrl+click after a confirmation), a packed history
  of up to 1,000,000 lines, search, selection modes, profiles (fonts, colour schemes, cursor), keyword highlighting.
* **Local shells**: cmd, Windows PowerShell and PowerShell 7 through the Windows pseudoconsole (ConPTY).
* **SSH** (libssh 0.11): password, public key, keyboard-interactive, the Windows OpenSSH agent and Pageant; host keys
  are always verified (an unknown key asks; a changed key is shown as a warning, and rejecting it is the default); ProxyJump chains; key generation (Ed25519, RSA)
  and append-only installation of public keys; automatic reconnect.
* **SFTP**: a browser with uploads and downloads of files and folders, drag and drop with Explorer, resume of interrupted
  transfers, and editing a remote file in your text editor (every save is uploaded; changes that were not uploaded are
  never thrown away without asking).
* **Port forwarding**: local, remote and SOCKS5 dynamic forwarding per saved session.
* **Telnet, raw TCP, serial** sessions, with a permanent "not encrypted" warning for Telnet and raw TCP.
* **X/Y/ZMODEM** over any terminal connection; every received file needs your confirmation.
* **Windows and tabs** (1.1): several windows, moving tabs and panes between them without losing the connection, clones,
  marks for new output and idle time, snapshots of a layout, sessions that open at start, a connect bar.
* **Locking** (1.1): a password blocks typing, closing and answering questions while connections stay up, and can hide the
  output; a scratchpad.
* **Productivity**: saved sessions in folders with favourites, credential sets, changing several sessions at once, imports
  from OpenSSH config (it never runs `ProxyCommand`), CSV, PuTTY and SecureCRT without passwords, session export/import
  without secrets, command palette, customisable shortcuts, broadcast input, macros and a
  button bar, logon actions, terminal logging.
* **Accessibility**: names and roles for every control and the terminal's visible text through UI Automation, checked
  automatically ([docs/windows/accessibility.md](docs/windows/accessibility.md)); not tried with a screen reader yet.

Details for users are in the [user guide](docs/user/README.md); measured numbers are in
[docs/performance.md](docs/performance.md).

## Installing

Download from the project's [releases](https://github.com/AhmedMaher1992/secureterminal/releases):

* `SecureTerminal-<version>-x64.msi`: installs for your Windows user into `%LOCALAPPDATA%\Programs\SecureTerminal`,
  no administrator rights needed;
* `SecureTerminal-<version>-win64-portable.zip`: unpack anywhere and run `securet.exe`.

**The downloads are not code-signed** (SecureTerminal is a non-commercial project). Windows SmartScreen shows *Windows
protected your PC*: choose **More info**, check the file name and click **Run anyway**. Check every download first
against `SHA256SUMS.txt` from the same release:

```powershell
Get-FileHash .\SecureTerminal-<version>-x64.msi -Algorithm SHA256
```

The hash must equal the file's line in `SHA256SUMS.txt`. More in [Getting started](docs/user/getting-started.md).
Each release also has an SBOM (`.cdx.json`) and `SecureTerminal-<version>-third-party-sources.zip` with the source of the
LGPL libraries it ships ([THIRD-PARTY-NOTICES.txt](THIRD-PARTY-NOTICES.txt)).

## Known limitations

These things were **never checked by a person**:

* **A screen reader** (Narrator, NVDA). Automated checks prove that every control has a name and a role and that the
  terminal's text can be read through UI Automation, not that SecureTerminal is pleasant to use with one.
* **A physical high-DPI monitor.** Every window was looked at in screenshots at 100, 150 and 200 %, made by scaling on a
  125 % monitor; moving the window between monitors with different scales was not tried.
* **Real serial hardware.** The serial code is tested against a simulated port only.
* **The real Windows OpenSSH agent and Pageant.** Agent support is tested against stand-ins for both.

**The Docker suites run only locally**: the tests against a real Linux OpenSSH server, telnetd and lrzsz are part of each
release's local verification, but not of the public CI, whose runners cannot run Linux containers. All tests ran on
Windows 11 and (in CI) Windows Server 2022; Windows 10 itself was not tested.

The steps for checking these by hand are in the
[manual test checklist](docs/release/manual-test-checklist.md); reports are welcome.

## Building on Windows

Requirements: MSVC 19.3x+ (Visual Studio 2022 or its Build Tools), CMake 3.25+, Ninja, Python 3, Qt 6.5+ (Core, Gui,
Widgets, Test) and, for SSH, libssh 0.11 built with mbedTLS by
[tools/libssh/build-libssh.bat](tools/libssh/build-libssh.bat) ([docs/ssh/building.md](docs/ssh/building.md)).

From a shell with the MSVC environment (`vcvars64.bat` or the "x64 Native Tools Command Prompt"):

```bat
set QT_ROOT=C:\Qt\6.8.3\msvc2022_64
set LIBSSH_ROOT=C:\deps\libssh\install
cmake --preset default
cmake --build --preset debug
cmake --build --preset release
ctest --preset debug
```

`QT_ROOT` and `LIBSSH_ROOT` are the only machine-specific input. The presets use *Ninja Multi-Config* (Debug and Release
share `build/`). Other presets: `werror` (warnings as errors), `asan` (MSVC AddressSanitizer), `fuzz` (libFuzzer replay
targets). Without libssh the build still succeeds and the program runs with local shells only.
`powershell -File tools\release.ps1` builds a release (ZIP, MSI, SBOM, third-party sources, `SHA256SUMS.txt`) in one
command ([docs/release/release.md](docs/release/release.md)).

## Running

```bat
build\src\Release\securet.exe
build\src\Release\securet.exe --shell pwsh --cwd D:\work
build\src\Release\securet.exe ssh://user@host --ssh-key %USERPROFILE%\.ssh\id_ed25519
build\src\Release\securet.exe --session "prod web"
```

`securet --version` prints the version, commit, Qt version and compiler. Settings, the session database and logs live in
the per-user application folders (**Help > About** shows them); `SECURETERMINAL_HOME` puts everything under one folder.

## Tests

`ctest --preset debug` runs every unit, integration and UI suite (UI suites use Qt's `offscreen` platform; configure
with `-DST_UI_TEST_QPA=windows` to run them on the real desktop). The SSH, SFTP and forwarding suites use a local
asyncssh test server (`pip install asyncssh==2.24.1`) and, when Docker is running, a throw-away Linux OpenSSH container
(`tests/ssh/docker`, bound to 127.0.0.1). A suite whose prerequisites are missing is reported as **Skipped**, never as
Passed. On GitHub's Windows runners the Docker suites are not run at all (`tools/ci.ps1` excludes them: those runners
cannot run Linux containers); they are part of the local release verification. Every run leaves its complete output in `build/Testing/qtest/`. Details:
[docs/ssh/testing.md](docs/ssh/testing.md).

## Reporting a vulnerability

Please do not open a public issue. Use GitHub's private vulnerability reporting:
[Report a vulnerability](https://github.com/AhmedMaher1992/secureterminal/security/advisories/new) (the repository's
*Security* tab). See [SECURITY.md](SECURITY.md) for what to include and what SecureTerminal does and does not protect.

## Documentation

**Index of every page:** [docs/README.md](docs/README.md). **What is planned:** [roadmap](docs/roadmap.md).

**Users:** [user guide](docs/user/README.md) · [SECURITY.md](SECURITY.md) · [CHANGELOG.md](CHANGELOG.md).
**Design:** [architecture](docs/architecture.md) · [threading](docs/threading.md) · [decisions](docs/decisions.md) ·
[terminal engine](docs/terminal-engine.md) · [performance](docs/performance.md) · [SSH](docs/ssh/architecture.md) ·
[SFTP](docs/sftp/architecture.md) · [forwarding](docs/forwarding/architecture.md) · [release](docs/release/release.md).
The phase reports (`docs/phase9-report.md` to `docs/phase16-report.md`) record how each part was built and measured.

## Layout

```
cmake/        compiler, sanitizer, version and install settings
docs/         user guide, design, decisions, testing and performance notes, phase reports
packaging/    WiX installer source
src/          common, app, terminal/core (engine, no Qt), terminal, ui, security, platform, storage, sessions,
              workspace, shell, ssh, sftp, forwarding, sshimport, conn (Telnet / raw TCP / serial), xfer (X/Y/ZMODEM)
tests/        unit/ (QtTest + CTest), ssh/ (test servers, Docker image), performance/, fuzz/, gallery/, uia/, soak/
third_party/  vendored SQLite amalgamation
tools/        dependency build, release, CI, gallery and notice scripts
```

## License

MIT, see [LICENSE](LICENSE). Third-party components and their licences: [THIRD-PARTY-NOTICES.txt](THIRD-PARTY-NOTICES.txt).
