# Changelog

## 1.2.0 (in development)

Commands and sending. **A database that 1.2 has opened cannot be opened by 1.1 any more**: 1.1 says so and changes nothing, and 1.2 keeps a
copy of the old one next to it. Sessions exported by 1.2 cannot be imported by 1.1.

### New

* **Delays for slow devices**: per session, a delay after every character or line, or wait for a prompt before the next line. They
  apply to everything that is sent for you (paste, buttons, macros), never to what you type. A bar shows the progress and has *Cancel*.

* **Command Manager**: your buttons and macros in folders, in a panel with a filter. A command is a text of one or more lines, or a macro.
* **Several button bars**: every folder can be a bar, and each window has its own choice.
* **Targets**: a command can go to the pane in front, to panes you choose, to this window or to all windows. Beyond the pane in front, the list
  of targets is always shown first.
* **Command window**: write several lines, look at them, and send the selection, the line or everything to one or many sessions. With a
  history (in memory only unless you choose otherwise) and a mode that sends every key at once, which is clearly marked.

* **Text files**: type a text file into a session, with a preview, a choice of line ends and the delays of the session; send a binary file byte
  for byte; write everything a session shows into a file until you stop it.
* **Against being logged out**: per session, send a text of your choice when nothing was sent for a while. Off by default, never at a
  password prompt, and switched off in imported sessions.

### Changed

* Buttons from 1.1 are commands now, in the folder *Button Bar*. Nothing about them changes.
* Importing a file shows what every macro and command in it would send.
* Text that is being sent stops at once when the session is locked, disconnected, or a file transfer starts in it. The rest is thrown away
  and reported, and never sent later. Keys typed meanwhile wait for the end of the line that is being sent. If the session asks for a password in
  the middle of a paste, the rest waits until it has been answered.

## 1.1.0 (Phase 16)

Windows, tabs and the session manager. **A database that 1.1 has opened cannot be opened by 1.0 any more**: 1.0 says so and
changes nothing. 1.1 keeps a copy of the old one next to it (`sessions.db.bak-v11-...`). To go back to 1.0, close SecureTerminal and
rename that copy to `sessions.db`. Sessions exported by 1.1 cannot be imported by 1.0.

### New

* **Several windows**: move a tab or a pane to another window by dragging it or from the menus. Connections, history, logs
  and file transfers go on.
* **Clone** a tab or pane: a second connection to the same target. It signs in again; a typed password is never reused.
* **Full screen** and **always on top** for each window.
* **Marks on tabs**: connection state as a shape, new output, idle time, and an optional colour per saved session.
* **Theme**: light, dark or follow Windows.
* **Connect bar**: type a session name, `user@host:port` or an `ssh://` address. Never a command or a password.
* **Recent connections** in the File menu. The list can be cleared and switched off.
* **Snapshots**: save windows, tabs and splits under a name and open them again.
* **Auto sessions**: sessions, folders and one snapshot that open at start. One that cannot connect holds nothing up.
* **Notification area**: minimise or close to it. Both are off by default.
* **Active Sessions**: a list of every open session in every window, to find, show, disconnect, reconnect and close them.
* **Edit several sessions** at once, with a preview and undo, and a **default session** for new ones.
* **Credential sets**: a user name and password that several sessions share, stored only in the Windows credential store.
* **Locking**: lock a session, a window or everything with a password. Connections stay up, nobody can type or close, and the
  output can be hidden. It does not replace locking Windows.
* **Scratchpad**: a tab for notes and text files. Only the path of a saved file is remembered, never the text.
* **Imports** from CSV files, PuTTY and SecureCRT's XML export. Passwords are never imported.

### Changed

* *Broadcast Input > Entire Workspace* is now **This Window**; **All Windows** is a choice of its own.
* <kbd>Alt+F4</kbd> closes the window; with one window that still ends the application.

### Fixed since 1.0.0

* **SFTP downloads** could fail at the very end with "Could not move the downloaded file into place" when another program,
  such as a virus scanner, had the new file open at that moment. SecureTerminal now waits for up to two seconds.
* **Saved passwords**: two copies of SecureTerminal with separate data folders, for example an installed and a portable one,
  deleted each other's saved passwords when they started. Every copy now cleans up only its own.
* **Short pauses on a slow disk**: when a session connected and when tabs changed, the window waited until the disk had
  stored a note about it. It no longer does. What you save yourself is still stored for certain.
* Renaming a favourite session added the star to its name.
* **Dark theme**: the float and close buttons of the panels and the small arrow of the button bar were hard to see.

### Fixed since 1.1.0-rc1

* **Questions during a lock**: a connection that was made again behind a lock could still ask about a new or changed host key,
  for a password, or whether to send a saved password unencrypted, and anybody could answer. These questions now wait until
  the session is unlocked; nothing is accepted, sent or stored before.
* SecureTerminal could crash when a pane was closed while it asked whether to send a saved password unencrypted (1.0.0 as well).
* A lock threw away a macro that was being recorded. It is offered for review after unlocking.
* A locked scratchpad lost its undo history and the place of its cursor.
* **Unsaved scratchpads** are no longer lost when you sign out of Windows: SecureTerminal keeps their text in a file that only
  you can open and offers it at the next start.
* After a sign-out that was called off, closing SecureTerminal did not ask about unsaved text any more.
* **X/Y/ZMODEM**: a received file was lost from its place when another program had it open at the end, and the transfer still said
  that it had been received. SecureTerminal now waits for up to two seconds, as for SFTP, and otherwise says where the data is
  (1.0.0 as well).

### Known limitations

Some things were never checked by a person, only by automated tests or not at all: a screen reader, a physical high-DPI monitor,
real serial hardware, the real Windows OpenSSH agent and Pageant, and dragging tabs between monitors with different scales. The
import from SecureCRT was built from published exports.

## 1.1.0-rc1 (Phase 15)

A release candidate. Everything that is new and changed in 1.1.0 was first in it.

## 1.0.0 (Phase 14)

The first final release. Fixes only since 1.0.0-rc3; no new features.

### Fixed since 1.0.0-rc3

* **Local shells in a very small pane**: after a pane was only one row high, the console of some Windows versions (found
  on Windows Server 2022) threw away what you typed next. The console now always has at least two rows.
* **Resumed uploads**: a new file whose upload continued after a lost connection ended up readable only by your account
  (0600) instead of with the usual permissions (0644), also inside a folder upload. A resumed upload that replaces a file
  still keeps that file's permissions, and its new content is never readable by others before that.
* **Permissions that cannot be restored**: when a server refuses to give a replaced file its old permissions, the
  transfer's *Status* (and for an edited file the status bar) says so; before, only the log did.
* **Downloads that replace a file on this computer** keep that file's access rights (a file only you could open became
  readable by everyone with access to its folder), and the old content stays until the new file is complete.

### Verified

* The libssh 0.11.1 source archive carries a good signature by the libssh release key (see `THIRD-PARTY-NOTICES.txt`).

### Known limitations

Some things were never checked by a person, only by automated tests or not at all: a screen reader, a physical
high-DPI monitor, real serial hardware, and the real Windows OpenSSH agent and Pageant. See *Known limitations* in the
user guide.

### The way to 1.0.0

What was added and fixed in the release candidates:
[1.0.0-rc3](https://github.com/AhmedMaher1992/secureterminal/blob/main/CHANGELOG.md#100-rc3-phase-13-release-candidate) ·
[1.0.0-rc2](https://github.com/AhmedMaher1992/secureterminal/blob/main/CHANGELOG.md#100-rc2-phase-12-release-candidate) ·
[1.0.0-rc1](https://github.com/AhmedMaher1992/secureterminal/blob/main/CHANGELOG.md#100-rc1-phase-11-release-candidate).

## 1.0.0-rc3 (Phase 13, release candidate)

A fixes-only release candidate, and the first public one (https://github.com/AhmedMaher1992/secureterminal).

### Fixed

* **Edited remote files**: changes that were not uploaded are never deleted silently any more. Closing the SFTP
  browser's tab or SecureTerminal asks first (**Upload Now**, **Save Copies...**, **Discard Changes**, Cancel); after a
  crash or when Windows ends the program, the next start offers the files (**Save Copies...**, **Discard**,
  **Decide Later**).
* **Uploads that replace a file** (editing, overwriting): the temporary copy on the server is readable only by your
  account until it replaces the file, also when the connection is cut half-way (it was readable by other accounts with
  0644 before); the file keeps its permissions as before.
* The "remote file changed" question no longer crashes when the SFTP browser closes while it is open, and an answer
  given while the connection was lost is not applied to a newer version on the server.
* The editor for remote files must be a program (`.exe`) given with its full path even when `settings.ini` is edited by
  hand: a `.cmd` or `.bat` there would have run through cmd.exe with the file's name.
* The clean-up of old edit folders never follows a junction or link and skips folders of other accounts.
* A first tab whose shell cannot be started shows the error and lets you pick another shell instead of a demo terminal;
  `--shell cmd.exe`, `powershell.exe` and `pwsh.exe` work like `cmd`, `powershell` and `pwsh`.
* Crash records: a stack overflow on a background thread now leaves a record too; only the newest 10 records are kept;
  each record says whether the user-interface thread crashed.
* Screen readers and other assistive technology can read the terminal's text (UI Automation Text pattern), and every
  control has a name (the Sessions panel's filter, list and tree, the SFTP path and tables, the colour swatches, and
  others).
* History uses less memory: about 99 bytes per 80-column line and 19 per empty line in a full 100,000-line history
  (122 and 42 before); scrolling, search and resizing are not slower.
* Clean-up of edit folders also works for an elevated administrator account.

### Changed

* The key dialog and the user guide say how generated keys are encrypted (libssh's aes128-cbc with bcrypt, 16 rounds)
  and give `ssh-keygen -p -a 100 -f <file>` to re-encrypt them with OpenSSH.
* Releases add `SecureTerminal-<version>-third-party-sources.zip` (the exact libssh and mbedTLS archives the release
  was built from, the build script, no patches) and list it in `SHA256SUMS.txt`; `THIRD-PARTY-NOTICES.txt` names the
  exact Qt build and its source.
* Downloads are not code-signed (a decision for this non-commercial project); the guide explains what SmartScreen shows
  and how to check a download with `SHA256SUMS.txt`.
* Vulnerabilities are reported through GitHub's private vulnerability reporting (SECURITY.md).

## 1.0.0-rc2 (Phase 12, release candidate)

### Added

* **Tools > Generate SSH Key...**: Ed25519 (default) or RSA 3072/4096, OpenSSH format, encrypted with a passphrase
  unless you decline after a warning, saved to a new file only your Windows account can open (existing files are never
  replaced). Shows the fingerprint and the public key with Copy buttons.
* **Install on Server / Install public key...**: adds a public key to `~/.ssh/authorized_keys` over SFTP (creates
  `~/.ssh` 700 and the file 600, never rewrites existing lines, adds nothing if the key is there) and offers to use the
  new key for the saved session.
* **Edit** in the SFTP browser: opens a remote file in your text editor (Options: *Editor for remote files*) and uploads
  every save; asks before overwriting a file that changed on the server; retries after a lost connection.
* Crash records: a crash writes a minidump and a short text record to the log folder (nothing is sent); the next start
  says where they are.
* Toolbar with the common actions, a hint in the empty Sessions panel, short tab titles (full path in the tooltip),
  adjustable terminal padding.

### Fixed

* Memory: each terminal kept a copy of everything it had received in an internal buffer (about 10 KB a minute for a
  busy pane, or the size of a whole file that was printed). Found by the 60-minute soak test.
* A socket stayed open after every closed SSH connection (libssh does not close a socket it was given).
* Replacing a file over SFTP keeps its permissions and, on OpenSSH servers, replaces it in one step instead of removing
  it first.
* Dialogs: duplicate keyboard shortcuts, fields that kept the Tab key, controls without accessible names, sizes that
  did not fit a 1366x768 screen at 150 %; clipped or unreadable text found in screenshots of every window at 100, 150
  and 200 % in light and dark mode.
* Text runs are clipped to their cells (no stray pixels next to wide glyphs); the scroll bar follows the terminal's
  colours.
* Waiting macros cost less during an output flood (literal prefilter for regular expressions).
* Release checksum lists are LF, without BOM, and pass `sha256sum -c`.

### Changed

* `ssh.dll` and mbedTLS are built with Control Flow Guard and CET shadow-stack compatibility from checked archives.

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
