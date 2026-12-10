# Sessions

A saved session remembers how to connect: protocol (SSH, local shell, Telnet, serial, raw TCP), host, port, user name,
authentication, terminal profile, logon actions, forwarding rules, reconnect behaviour and buttons.

## Creating and opening

* **Sessions > New SSH Session...**, **Sessions > New Local Session...**, **Sessions > New Telnet Session...**,
  **Sessions > New Serial Session...** and **Sessions > New Raw TCP Session...** open the session editor.
* Double-click a session in the Sessions dock to open it in a new tab. Right-click it for *Open in New Pane*, *Open in
  Current Pane*, *Edit...*, *Duplicate*, *Rename*, *Move to...*, *Delete*, *Open SFTP* and *Port Forwarding...*.
* **Sessions > New Folder...** organises sessions in folders; the dock can also show only *Favorites* or the *Recent*
  sessions (the 50 last used).

## Passwords and secrets

A password or key passphrase is never stored in SecureTerminal's own files. If you choose to save one, it goes to the
Windows Credential Manager under your Windows account. Without a saved secret, SecureTerminal asks when it connects.

## Terminal profiles

**Sessions > Terminal Profiles...** edits fonts, colours (Dark, Light, Solarized, High Contrast or your own), cursor,
bell, scrollback, terminal type, keyword highlighting and logging defaults. A session uses its own profile or the default
one, which you choose in **Tools > Options...**.

## Startup

**Tools > Options...** (or **Sessions > Startup**) decides what happens at start: open a local terminal, start with an
empty workspace, or restore the previous workspace (tabs, splits and the sessions in them; nothing reconnects that
needs a password without asking).

## Reconnect

A saved session can reconnect automatically (off, ask, or automatic with increasing delays). **Tab > Reconnect**
(<kbd>Ctrl+Shift+R</kbd>) reconnects the active pane at any time. Authentication or host-key failures are never retried
on their own.

## Import and export

* **Sessions > Import OpenSSH Configuration...** reads `~/.ssh/config` (hosts, users, ports, keys, ProxyJump). Commands in
  it (`ProxyCommand`, `LocalCommand`, `Match exec`) are never run.
* **Sessions > Export Sessions...** writes the sessions, folders, profiles, macros and buttons to a JSON file without any
  password or credential reference. **Sessions > Import Sessions...** shows what a file contains before anything is
  added; nothing existing is overwritten, and imported forwarding rules start disabled.
