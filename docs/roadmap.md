# Roadmap: feature parity with SecureCRT

What SecureCRT offers and SecureTerminal 1.0.0 does not, and the order in which to add it.

* **Compared against**: SecureCRT 9.7.4 as described on the vendor's public product, feature, Windows-capabilities and
  history pages, read on 2026-12-14. Features are named in our own words. Release notes older than 9.7 were not read.
* **Compared with**: SecureTerminal 1.0.0 (commit `f04ad9b`), checked in the source, not only in the documentation.
* SecureTerminal is an independent project, not affiliated with VanDyke Software. "Parity" means comparable capability,
  not a copy of another product's interface, file formats or wording.

Status values: **planned** (release named), **study first** (depends on a library or a decision; a feasibility note comes
before any code), **not planned** (reason given). ✓: in a finished release.

## Already at parity (not listed again below)

SSH2 with password, public key, keyboard-interactive and agent authentication, agent forwarding, host key checking, jump
hosts, key generation and public-key upload, local, remote and dynamic port forwarding, automatic reconnect and keepalives;
Telnet, raw TCP, serial and local shell sessions; xterm/VT100/VT220 emulation with 256 and 24-bit colour, mouse reporting,
rewrap on resize and a large history; tabs and split panes; a session tree with folders, filter and duplicate; Quick
Connect; session export/import; restoring the last workspace at start; keyword highlighting; colour schemes, fonts and
cursor styles; font size by Ctrl+wheel; multi-line paste confirmation; search; X/Y/ZMODEM; a graphical SFTP browser with
drag and drop, resume and remote editing; a button bar; logon actions and a remote start-up command; sending input to
several panes; session logging with templates and timestamps; customisable shortcuts; per-user MSI and portable ZIP.

## Gaps

### A. Windows, tabs and the session manager -> 1.1

**Done: A1 to A14 are in 1.1.0** (reports: [Phase 15](phase15-report.md), [Phase 16](phase16-report.md)). The owner publishes the
release; until then it is a draft. A14: the
format of SecureCRT's XML export was read off published exports; what they do not show is not assumed
([session manager](sessions/session-manager.md)).

| # | Feature | Notes |
|---|---|---|
| ✓ A1 | Several main windows; move a tab to a new or another window by menu and by dragging | panes keep their connection while moving |
| ✓ A2 | Clone a tab or pane (a second connection to the same target) | saved and Quick Connect sessions |
| ✓ A3 | Named snapshots: saved sets of sessions with their layout, opened on demand | extends workspace persistence |
| ✓ A4 | Auto sessions: chosen sessions or folders connect at start | next to "restore last workspace" |
| ✓ A5 | Connect bar with completion over saved sessions and recent hosts; recent-sessions list | |
| ✓ A6 | Active Sessions panel: every open connection with its state; multi-select disconnect, close, lock | |
| ✓ A7 | Default session, and editing several sessions at once (apply chosen settings to a selection or folder) | |
| ✓ A8 | Credential sets: named user/secret pairs shared by many sessions, "always ask" option | secrets stay in Credential Manager |
| ✓ A9 | Session lock: a password blocks typing and closing, optionally hides the output | |
| ✓ A10 | Full screen, always on top, minimise to the notification area with a session menu there | |
| ✓ A11 | Tab indicators for new output, idle and locked; optional tab colour per session | connection state exists |
| ✓ A12 | Scratchpad tab: local notes, can be saved | |
| ✓ A13 | Theme choice: light, dark or follow the system | follows the system today |
| ✓ A14 | Import sessions from CSV/delimited text, and from a SecureCRT XML export and PuTTY's saved sessions (never passwords) | conflict choices as in the existing import |

### B. Commands, sending and logging -> 1.2

| # | Feature | Notes |
|---|---|---|
| B1 | Command Manager: commands in named folders in a dock, shared with the button bar; several button bars; a button can target all sessions | |
| B2 | Command window: compose several lines with history, send to the active, selected, visible or all sessions; a "send keys immediately" mode | |
| B3 | Send delays: per character, per line, or wait for a prompt before the next line | for paste, macros and commands |
| B4 | Send ASCII (a file as input), Receive ASCII (output to a file), Send Binary | |
| B5 | Kermit transfers | |
| B6 | Dropping a file on a terminal offers the transfer methods available there | SFTP drop exists |
| B7 | Key map editor: any key or combination, per session, sends a string or runs a command, macro or menu function; Alt-as-Meta option | application shortcuts exist |
| B8 | Anti-idle with a custom string as well as the protocol's no-op | keepalive exists |
| B9 | Logging: custom text at connect, disconnect and per line; pause and resume; a new file at midnight; a command-line switch | templates and timestamps exist |
| B10 | Ad hoc highlight bar: highlight a word in the current pane without editing the profile | |
| B11 | Text-mode SFTP tab (`sftp>` prompt) next to the graphical browser | |
| B12 | Built-in TFTP server, bound to one client address, started by hand or with a session | off by default |
| B13 | Release builds made by GitHub's runners with provenance attestations | not a SecureCRT feature; needed for many releases |

### C. Connections and SSH options -> 1.3

| # | Feature | Notes |
|---|---|---|
| C1 | Outgoing proxies for SSH, Telnet and raw TCP: SOCKS4, SOCKS5 with authentication, HTTP CONNECT; named proxy definitions used by sessions | |
| C2 | Telnet over TLS | Windows SChannel, no new library |
| C3 | Serial over a named pipe (virtual machines) | |
| C4 | Per-session choice and order of ciphers, key exchange, MACs and host key algorithms | only host keys are set today |
| C5 | SSH compression | field reserved in the model |
| C6 | OpenSSH user certificates, with separate certificate and key locations | libssh supports them |
| C7 | Managing agent keys from the application: list, add, remove in the Windows OpenSSH agent; load chosen keys at start | uses external agents today |
| C8 | Importing PuTTY PPK keys (conversion to OpenSSH format) | own parser; version 3 needs Argon2 |
| C9 | A local program as the transport ("proxy command") and a local program before connecting (port knocking) | started directly with an argument list, never through a shell, never taken from an imported file |
| C10 | Registering as the handler for `ssh://` and `telnet://` links; command-line parity for every session type | `ssh://` on the command line exists |
| C11 | Web search for the selection, open a URL from the context menu | OSC 8 links exist |

### D. Terminal -> 1.4

| # | Feature | Notes |
|---|---|---|
| D1 | Character encodings besides UTF-8: ISO 8859, Windows code pages, Shift-JIS, EUC-JP/KR, GBK, Big5; national replacement sets | engine stays Qt-free: own tables |
| D2 | 80/132-column switching with a font per mode; fixed rows and columns; scaling the font with the window | |
| D3 | Double-width and double-height lines; blinking text | blink is drawn steady today |
| D4 | Printing: screen, selection, automatic; printer-controller mode (the host prints to a local printer); print settings | Qt PrintSupport is installed |
| D5 | Hex view of the incoming data per pane | |
| D6 | Trace view: protocol negotiation and raw display for troubleshooting | never secrets |
| D7 | Copy with colours and fonts (RTF/HTML on the clipboard) | |
| D8 | Window transparency for active and inactive windows | |
| D9 | Right-to-left text | bidi algorithm; study the cursor model first |
| D10 | Grapheme clusters, opt-in OSC 52 | beyond SecureCRT; planned before this roadmap |

### E. More emulations -> 1.5 and 1.6

| # | Feature | Notes |
|---|---|---|
| E1 | VT320, ANSI and SCO ANSI, Linux console | 1.5; one emulation interface, tests from each terminal's documentation |
| E2 | Wyse 50/60, TVI 910/925 | 1.5; different control model (not ANSI) |
| E3 | Further xterm keyboard variants (R6, modifyOtherKeys levels) | 1.5 |
| E4 | TN3270 | 1.6; block mode, EBCDIC, its own screen model and keyboard |

### F. Scripting -> 1.7

| # | Feature | Notes |
|---|---|---|
| F1 | Python scripts with an object model for sessions, screens (wait for text, send), tabs, dialogs and file transfers | **changes the recorded decision "no general scripting language"**; scripts run in a helper process, only when the user starts them, never from an import or a server |
| F2 | Recording to a script; running scripts from buttons, keys, logon and the command line | macros stay |
| F3 | Script editor tab with syntax colouring | |

### G. Authentication and forwarding that need other libraries -> 1.8 (study first)

| # | Feature | Notes |
|---|---|---|
| G1 | X11 forwarding | needs an X server on the PC to be useful; protocol side is testable without one |
| G2 | Kerberos (GSSAPI) authentication and key exchange | libssh needs a GSSAPI library; Windows SSPI is not supported by it |
| G3 | Smart cards and tokens through PKCS#11, PKCS#12 files | libssh needs its OpenSSL backend for PKCS#11; today's build uses mbedTLS. Cards already work through an agent |
| G4 | X.509 certificates as SSH user and host keys | not implemented by libssh at all |

### H. Windows extras and administration -> 1.9

| # | Feature | Notes |
|---|---|---|
| H1 | RDP sessions in a tab | Windows' own RDP control; ActiveQt is not in the current Qt install |
| H2 | Dial-up through a modem (TAPI) | |
| H3 | Per-machine MSI, a policy file that locks options, customisable menus and tool bars | |
| H4 | Update check at start | off by default; one request, nothing about the user |
| H5 | Command-line companions (shell, copy, SFTP, key tools) | |
| H6 | Settings folder choice for sharing sessions without secrets | `SECURETERMINAL_HOME` exists |

### I. Other platforms -> 2.0

| # | Feature | Notes |
|---|---|---|
| I1 | Linux build | PTY backend, secret service, packaging |
| I2 | macOS build | PTY backend, Keychain, notarisation is the owner's decision |

## Not planned

| Feature | Why |
|---|---|
| SSH1 | The protocol is broken and no maintained library implements it. |
| A FIPS 140-validated mode | Validation belongs to a certified crypto module, not to application code. A switch that allows only FIPS-approved algorithms can be added in 1.3 (C4) without that claim. |
| TIS and Wingate proxies | Obsolete products; C1 and C9 cover real needs. |
| VBScript, JScript and PerlScript | Windows is retiring VBScript; one language (Python, F1) is maintained well instead of four badly. |
| Integration with a separate file-transfer product; FTP, FTPS, SCP, WebDAV and S3 | Those belong to SecureFX, not SecureCRT. The SFTP browser is built in. |

## Order and reasons

1. **1.1 (A)** and **1.2 (B)**: what is used every day, no new library, no change to the engine.
2. **1.3 (C)**: connection options, still without new libraries.
3. **1.4 (D)** then **1.5/1.6 (E)**: engine work; encodings come before the older emulations that need them.
4. **1.7 (F)**: scripting after the object model it exposes (sessions, tabs, transfers, commands) is complete.
5. **1.8 (G)**: needs feasibility notes and possibly another crypto backend; isolated so it cannot hold up the rest.
6. **1.9 (H)**, **2.0 (I)**: Windows-only extras, then other platforms.

Every release follows the process of 1.0.0: targets before measurements, a failing test before each fix, full suites in
Debug and Release with Docker, werror, ASan, fuzzing for every new parser, UI checks on the real display, a soak, green CI,
and a draft release that only the owner publishes.
