# Changelog

## 1.0.0-rc1 (Phase 11, release candidate)

First release candidate: review fixes, application identity, packaging and documentation.

### Fixed

* X/YMODEM receives no longer append to a leftover partial file of the same name; only a ZMODEM resume whose CRC
  matches keeps a partial file.
* A password prompt that echoes asterisks (sudo with `pwfeedback`) is now treated as secret for the whole answer, until
  Enter, Ctrl+C or Ctrl+D: before, only the first key was kept out of broadcast input and macro recordings.
* Macro and logon waits search output incrementally: during an output flood a waiting macro no longer costs 40 % (plain
  text) to 89 % (slow regular expression) of the terminal's speed. A pattern too slow for the output stops the macro
  with a message.
* A *Send saved password* macro step must directly follow a *Wait for* step (checked when editing, saving, importing
  and running).
* *Keep both* in a file transfer never falls back to the original name (which replaced the existing file) when no
  numbered name is free.
* `CONIN$`, `CONOUT$`, `COM¹`-`COM³`, `LPT¹`-`LPT³`, `COM0`, `LPT0` and device names with trailing spaces before the
  extension are refused as names of received files (SFTP and X/Y/ZMODEM).
* Copies of a saved password made by macros and logon actions are wiped after sending.
* Preferences that were written to the Windows registry are kept in `settings.ini`.

### Added

* Tools > Options: startup, default shell and profile, ZMODEM offers and download folder, button bar, terminal log
  folder, application log level, confirmations.
* Help menu with About SecureTerminal (versions of Qt, libssh, mbedTLS and SQLite, data and log folders) and the
  third-party notices; THIRD-PARTY-NOTICES.txt.
* Application icon, version resource, manifest (per-monitor DPI, long paths), `securet --version`.
* Per-user MSI installer and portable ZIP; release script with SBOM (CycloneDX) and SHA-256 lists; CI workflow.
* User guide (docs/user), SECURITY.md, this changelog.

### Changed

* Release binaries are built with Control Flow Guard, CET compatibility and reproducible (`/Brepro`) time stamps.
* The Demo menu and the demo terminal appear only with `--diagnostics`.

### Known limitations

* Not Authenticode-signed. `ssh.dll` is not CET-compatible until libssh is rebuilt with the updated build script.
* Not verified on real serial hardware, against a telnetd that asks for the terminal type, with drops onto a real
  Explorer window, or on a high-DPI display (manual checklist: docs/release/manual-test-checklist.md).

## Before 1.0.0-rc1

Development phases 0-10 (terminal engine, local shells, SSH, saved sessions, workspace, SFTP, forwarding, productivity,
connection features, Telnet/serial/raw TCP, X/Y/ZMODEM, macros): see `README.md` and the phase reports in `docs/` in the
source repository.
