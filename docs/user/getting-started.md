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

## The window

* Tabs across the top, each holding one or more panes (split with **Pane > Split Horizontally (new pane below)** and
  **Pane > Split Vertically (new pane to the right)**).
* The **Sessions** dock on the left lists saved sessions (toggle it with **Sessions > Sessions**).
* The button bar under the menu (see [Macros and buttons](macros-buttons.md)).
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
