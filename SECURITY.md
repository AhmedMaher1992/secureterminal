# Security notes for SecureTerminal

For administrators and security reviewers. User guide: [docs/user/README.md](docs/user/README.md). Design details and
per-feature security reviews are in the source repository: `docs/architecture.md` and the security sections of the pages
under `docs/` (they are not installed).

## Where secrets live

| Secret | Where | Not stored in |
|---|---|---|
| Saved passwords and key passphrases | Windows Credential Manager, per Windows user (generic credentials `SecureTerminal/<opaque reference>`), protected by Windows (DPAPI) | the session database, `settings.ini`, exports, logs |
| Passwords typed at a prompt | memory only, wiped after use (`SecureString`) | anywhere on disk |
| Private keys | your key files (SecureTerminal reads them, never copies them) or your SSH agent (Windows OpenSSH agent, Pageant) | SecureTerminal's folders |
| Host keys (public) | `known_hosts` in the data folder (OpenSSH format) | - |

The session database (`sessions.db`, SQLite) holds only an opaque reference to a saved secret. Exports
(**Sessions > Export Sessions...**) contain neither secrets nor references. A macro or logon step that sends a password
refers to the session's saved secret; it never contains the password, and the database refuses one that does.
Copies of a secret that the macro and logon runners make are overwritten after use, and so are the input buffers of the
Telnet, raw TCP and serial connections (SSH did already); secrets may still remain in short-lived codec temporaries and
the operating system's socket buffers.

## What is not protected

* **Telnet and raw TCP** send everything unencrypted, passwords included. Panes show a permanent *Not encrypted* strip
  and SecureTerminal asks before it sends a saved password over them, but anyone on the network path can read the
  traffic. Use SSH.
* **Scratchpads** are not stored, with one exception: text that was not saved when Windows ends the session is kept in a file
  of the data folder that only your account can open, until you have answered at the next start.
* **Terminal logs** record what the server sends, which can include secrets (echoed passwords, tokens, keys, private
  data). They are plain files, not encrypted. A warning is shown before every manual start; automatic logging is a
  per-profile choice. The application log (`securet.log`) never records typed input and removes secrets from its
  messages, but it does contain host names, user names and file paths.
* **Macro text** is stored in the session database and in exports as plain text. Do not put secrets in *Send text*
  steps: use a *Send saved password* step, which must directly follow a *Wait for* step.
* **Broadcast input and the macro recorder** recognise password prompts heuristically (the list of recognised prompts is
  in `docs/productivity/broadcast.md` in the source repository). A prompt worded differently is not recognised:
  input typed there is broadcast or recorded like any other.
* **Agent forwarding** (off by default) lets the server use your agent's keys while you are connected.
* **The clipboard**: copied terminal text is on the Windows clipboard (and in clipboard history if Windows keeps one).
  Applications in the terminal cannot write the clipboard (OSC 52 is ignored).
* **Locally**, anything running as your Windows user can read your Credential Manager entries, data folder and logs.
  SecureTerminal does not defend against malware in your own session.

## What a server can and cannot do

A server sends terminal output and, if you accept, files. It cannot run programs on your computer: escape sequences
cannot write files or the clipboard, links open only after Ctrl+click and a confirmation (http/https only), ZMODEM's
remote-command feature is always refused, received files need your confirmation and cannot leave the chosen folder or
name a Windows device, and `~/.ssh/config` imports never run `ProxyCommand`, `LocalCommand` or `Match exec`. Host keys
are verified on every connection; a changed key is never accepted silently.

## Installation

The MSI installs per user without administrator rights; the program runs as the user (manifest: `asInvoker`).
Release binaries are built with ASLR (high-entropy), DEP, Control Flow Guard and CET shadow-stack compatibility
(`ssh.dll` and its statically linked mbedTLS are built by `tools/libssh/build-libssh.bat` with Control Flow Guard
and CET compatibility since 1.0.0-rc2). The SBOM (`SecureTerminal-<version>.cdx.json`) lists every component with its
version and hash.

**Releases are not code-signed.** SecureTerminal is a non-commercial project and its ZIP, MSI, `securet.exe` and
`ssh.dll` carry no Authenticode signature (Qt's and Microsoft's DLLs keep their publishers' signatures). Windows
SmartScreen shows *Windows protected your PC* and the installer *Unknown publisher*; the user guide's
[Getting started](docs/user/getting-started.md) page says how to continue. Verify every download against
`SHA256SUMS.txt` from the same release (`Get-FileHash <file> -Algorithm SHA256` in PowerShell, or
`sha256sum -c --ignore-missing SHA256SUMS.txt`) before running it. The release script keeps an optional signing step for
anyone who builds and signs their own release.

Crash records (1.0.0-rc2) stay on the machine: a minidump and a short text record in the log folder; nothing is sent.
See [Troubleshooting](docs/user/troubleshooting.md) for what they contain.

## Supported versions

| Version | Security fixes |
|---|---|
| 1.0.x (the newest release) | yes |
| 1.1.0-rc1 (release candidate) | fixed in the next candidate or in 1.1.0 |
| 1.0.0-rc1, -rc2, -rc3 and earlier builds | no: install 1.0.0 |

There is one maintained line. A fix is published as a new release; older ones are not patched. SecureTerminal does not
check for updates by itself: watch the repository's releases.

## Reporting a vulnerability

Do not open a public issue. Report it privately through GitHub's private vulnerability reporting:
[Report a vulnerability](https://github.com/AhmedMaher1992/secureterminal/security/advisories/new) (the repository's
*Security* tab > *Report a vulnerability*). Include the version (**Help > About SecureTerminal**, *Copy*), steps to
reproduce and, if possible, the relevant part of `securet.log` (it contains no passwords or typed input, but it does
contain host names, user names and file paths: remove what you do not want to share). The report stays private between
you and the maintainer until a fix is published.
