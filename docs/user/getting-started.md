# Getting started

## Installing

* **Installer (MSI)**: run `SecureTerminal-<version>-x64.msi`. It installs for your Windows user only, into
  `%LOCALAPPDATA%\Programs\SecureTerminal`, adds *SecureTerminal* to the Start menu and needs no administrator rights.
  A newer installer upgrades an older installation in place. Uninstall from *Settings > Apps*; your settings, saved
  sessions and logs are kept.
* **Portable ZIP**: unpack `SecureTerminal-<version>-win64-portable.zip` anywhere and run `securet.exe`. To keep
  settings and data next to the program, set the environment variable `SECURETERMINAL_HOME` to a folder before starting it.

Windows 10 or 11, 64-bit. Nothing else needs to be installed: the Qt libraries, libssh and the Visual C++ runtime come
with the program.

### The downloads are not signed

SecureTerminal is a free, non-commercial project and its releases are **not code-signed** (Authenticode). Windows
therefore cannot show a publisher, and the first start may be stopped:

* **Microsoft Defender SmartScreen** shows *Windows protected your PC* for the MSI, or for `securet.exe` from the ZIP.
  Click **More info**, check that the file name is the one you downloaded, then **Run anyway**. The installer's own
  prompt says *Unknown publisher*.
* A ZIP downloaded with a browser carries the "downloaded from the Internet" mark, and so do the files you unpack from
  it. Unblocking the ZIP before unpacking (right-click > *Properties* > **Unblock**) avoids a prompt per file.

Because no signature vouches for the files, **check them yourself before the first run**: every release has a
`SHA256SUMS.txt` with the SHA-256 of the ZIP, the MSI, the SBOM and the third-party sources archive. Download it from the
same release page and compare, in PowerShell in your download folder:

```powershell
Get-FileHash .\SecureTerminal-<version>-x64.msi -Algorithm SHA256
Get-Content .\SHA256SUMS.txt
```

The hash printed by `Get-FileHash` must equal the line for that file in `SHA256SUMS.txt` (case does not matter). With
Git for Windows or WSL, `sha256sum -c --ignore-missing SHA256SUMS.txt` checks every file at once. If a hash differs, do not
run the file. A checksum list from the same page only protects against a damaged or swapped download, not against a
compromised release page; compare with the hash in the release notes on the project's repository when in doubt.

### Replacing the Qt or libssh DLLs

SecureTerminal links Qt (LGPL-3.0) and libssh (LGPL-2.1) dynamically, so you may replace those libraries with your own
builds of compatible versions. In the installed folder (`%LOCALAPPDATA%\Programs\SecureTerminal` for the MSI, or the
unpacked ZIP folder):

* **libssh**: `ssh.dll` (libssh 0.11.x with mbedTLS, built as described in `tools/libssh/build-libssh.bat` in the
  third-party sources archive or the source repository).
* **Qt**: `Qt6Core.dll`, `Qt6Gui.dll`, `Qt6Widgets.dll`, `platforms\qwindows.dll` and `styles\qmodernwindowsstyle.dll`
  (Qt 6.8.x built with MSVC 2022 for x64; the exact version and source location are in `THIRD-PARTY-NOTICES.txt`).

Close SecureTerminal, keep a copy of the original files, copy yours over them with the same names, and start it again
(`securet --version` shows the Qt version it runs with). A replaced library is not covered by the release's
`SHA256SUMS.txt`; an MSI repair or upgrade puts the original files back.

## The window

* Tabs across the top, each holding one or more panes (split with **Pane > Split Horizontally (new pane below)** and
  **Pane > Split Vertically (new pane to the right)**).
* The **Sessions** dock on the left lists saved sessions (toggle it with **Sessions > Sessions**).
* The button bar under the menu (see [Macros and buttons](macros-buttons.md)).
* More windows, moving tabs between them and what the marks on a tab mean: [Windows and tabs](windows.md).
* Connecting from one field, saved arrangements and sessions that open at start:
  [Connect bar, snapshots and start](quick-access.md).
* The status bar shows messages; a red banner appears while broadcast input is on.

When SecureTerminal starts it opens a local terminal (cmd, Windows PowerShell or PowerShell 7). Change that in
**Tools > Options...** (start with an empty workspace, or restore the tabs of the last session).

## First connections

* Local shell: **File > New Tab** (<kbd>Ctrl+Shift+T</kbd>) opens the default shell; **File > New Local Terminal** lists
  every shell found.
* SSH: **File > Quick Connect...** (<kbd>Ctrl+Shift+Q</kbd>), enter `user@host` (and a port if it is not 22). The first
  time, SecureTerminal shows the server's host-key fingerprint and asks whether to trust it; compare it with what the
  server's administrator gave you. Quick Connect can also open Telnet, raw TCP and serial connections, and **Save As**
  keeps the connection as a saved session.
* From the command line: `securet ssh://user@host:2222`, `securet --session "prod web"`, `securet --shell pwsh`.

## Command palette and options

<kbd>Ctrl+Shift+P</kbd> opens the command palette: type part of any command (including every macro and button) and press
Enter. **Tools > Options...** holds the settings that are not per session: startup, default shell and profile, ZMODEM
offers and download folder, the button bar, the terminal log folder, the application log level and confirmations.
**Help > About SecureTerminal** shows the version, the library versions and where your data is stored.
