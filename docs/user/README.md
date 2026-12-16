# SecureTerminal user guide

SecureTerminal 1.2 is a terminal and SSH client for Windows 10 and 11: local shells, SSH with SFTP and port forwarding,
Telnet, serial ports and raw TCP, X/Y/ZMODEM transfers in the terminal, macros, and commands in folders and on button bars.

| Page | What it covers |
|---|---|
| [Getting started](getting-started.md) | Installing, the first connection, the window |
| [Windows and tabs](windows.md) | Several windows, moving and cloning tabs, full screen, the marks on a tab, themes |
| [Connect bar, snapshots and start](quick-access.md) | Connecting from one field, recent connections, saved arrangements, sessions that open at start, the notification area |
| [Sessions](sessions.md) | Saved sessions, folders, profiles, startup, import and export |
| [Managing many sessions](session-manager.md) | Active sessions, changing several at once, default session, credential sets, imports from other programs |
| [Locking and the scratchpad](locking.md) | Locking a session, a window or everything; a tab for notes |
| [SSH keys and agent](ssh-keys-agent.md) | Passwords, key files, creating keys and putting them on a server, the Windows OpenSSH agent and Pageant, host keys |
| [SFTP](sftp.md) | Browsing, uploading and downloading files |
| [Port forwarding](forwarding.md) | Local, remote and SOCKS forwarding, jump hosts |
| [Telnet, serial and raw TCP](telnet-serial-raw.md) | Connections without SSH |
| [File transfers in the terminal](file-transfers.md) | ZMODEM, YMODEM, XMODEM |
| [Macros and buttons](macros-buttons.md) | Recording, editing and running macros; the button bar |
| [Commands](commands.md) | The Command Manager, several button bars, the command window |
| [Sending text to a session](sending.md) | Delays for slow devices, waiting for a prompt, what stops it |
| [Logging](logging.md) | Terminal logs and the application log |
| [Keyboard shortcuts](shortcuts.md) | Every default shortcut and how to change them |
| [Troubleshooting](troubleshooting.md) | Common problems and where to look |

## Known limitations

These things were **never checked by a person**, only by automated tests with stand-ins:

* **A screen reader** (Narrator, NVDA): names, roles and the terminal's text are checked automatically, the experience is
  not.
* **A physical high-DPI monitor**: checked in screenshots at 100, 150 and 200 % that were made on a 125 % monitor.
* **Real serial hardware**: the serial code is tested with a simulated port.
* **The real Windows OpenSSH agent and Pageant**: agent support is tested with stand-ins for both.

The tests against a real Linux server (SSH, SFTP, Telnet, ZMODEM) run in Docker containers, and only on the developer's
computer before a release, not in the project's public CI. Windows 10 itself was not tested, only Windows 11 and Windows
Server 2022.

If one of these does not work for you, please open an issue at
<https://github.com/AhmedMaher1992/secureterminal/issues>.

## Conventions

Menu commands are written as **Menu > Command**, keys as <kbd>Ctrl+Shift+T</kbd>. Every menu path and
shortcut in these pages is checked against the application by `test_user_docs`. Security notes for administrators:
[SECURITY.md](../../SECURITY.md) (installed next to `securet.exe`, like `CHANGELOG.md`).
