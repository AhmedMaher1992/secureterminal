# Environment analysis and technology decisions

## Environment found (2026-10-27)

| Item | Result |
|---|---|
| OS / arch | Windows 11 (10.0.22631) x64 |
| Repository | Empty directory, not a Git repo (initialized as part of Phase 0) |
| CMake / Ninja / Git / Python | 4.4.2 / 1.13.0 / 2.45.2 / 3.12 (all present) |
| winget | present |
| Compilers at start | **none** (no MSVC, MinGW, Clang) |
| Windows SDK, Visual Studio, Qt, vcpkg, Conan | **none** |
| OpenSSL, SQLite, libssh2, clang-tidy, cppcheck, debuggers | **none** |
| Admin rights | **no** |
| Network | GitHub, Microsoft CDNs, PyPI reachable; `download.qt.io` and its mirrors effectively unreachable (< 20 KB/s or timeouts) |

### What was done about it (with user approval)

* Visual Studio Build Tools via winget **failed** (needs elevation, exit code 5002).
* Installed a user-level MSVC 14.44 toolchain + Windows SDK 10.0.26100 to `D:\toolchain\msvc`
  using Microsoft's own VS channel manifests (no admin needed).
* Qt binaries could not be downloaded (aqtinstall; mirrors unreachable), so **Qt 6.8.3 qtbase was built from
  source** (GitHub tag `v6.8.3`, Debug+Release, Core/Gui/Widgets/Test; network, SQL, XML, printsupport,
  DBus disabled) into `D:\toolchain\Qt-6.8.3`.
* The project itself only needs `QT_ROOT` (or `CMAKE_PREFIX_PATH`) pointing at any Qt 6.5+ install, so a
  regular Qt installer/aqt install works equally well.

### Follow-up environment check (2026-11-01)

The initial shell did not expose the prior user-level toolchain. It was restored and completed for Phase 7:

* MSVC 14.44 and Windows SDK were installed under `D:\toolchain\VSBuildTools`; Qt 6.8.3 is at
  `D:\toolchain\Qt-6.8.3\6.8.3\msvc2022_64`.
* mbedTLS 3.6.2 and libssh 0.11.1 were built under `D:\toolchain\deps\install`. The earlier vcpkg libssh 0.10.6
  package could not be staged because its obsolete pkgconf/MSYS2 download returned 404; Phase 7 requires libssh 0.11
  APIs, so CMake now enforces 0.11 or newer.
* SQLite 3.54.1 is vendored in `third_party/sqlite`; its CMake target is self-contained.
* Debug and Release builds and their full suites pass. The warnings-as-errors build and selected Phase 7 tests pass;
  forwarding, jump-host, OpenSSH-import, and migration tests also pass under MSVC AddressSanitizer. With this
  user-level toolchain, use `CMAKE_TRY_COMPILE_CONFIGURATION=Release` and
  `CMAKE_MSVC_DEBUG_INFORMATION_FORMAT=Embedded` to avoid the installed PDB server mismatch. ASan uses `/Z7`
  embedded symbols and its matching MSVC runtime directory must be on `PATH` when running tests.
* The app's opt-in public smoke test passed against both listed SFTP services: Rebex SSH/SFTP (including its SSH
  terminal channel) and Wing FTP SFTP. Only authentication and read-only directory listings were performed. A
  downloaded portable Windows OpenSSH `sshd.exe` also ran as a temporary unprivileged loopback server; the app's
  public smoke target passed public-key SSH, PTY-channel, and SFTP checks against it.
* No separate Linux OpenSSH server was available. `test_ssh_realworld` still skips because the Git for Windows MSYS
  `sshd`/POSIX shell fixture is not installed; its full-screen shell/program checks therefore remain unvalidated.
  *Superseded 2026-12-06 (Phase 8b):* a Linux OpenSSH container (`tests/ssh/docker`, Docker Desktop 25.0.3) now runs
  `test_ssh_realworld` and `test_ssh_docker`; see [ssh/testing.md](ssh/testing.md). The Alpine packages were taken from
  Docker's layer cache of an earlier build; no package download happened in Phase 8b.

## Decisions

| Area | Decision | Why |
|---|---|---|
| Language | C++20 | `<format>`, concepts, designated init; supported by MSVC 19.44, GCC 11+, Clang 15+ |
| GUI | Qt 6 Widgets | Native look, mature text/input handling, one custom-painted terminal widget, LGPL |
| Build | CMake >= 3.25 + Ninja Multi-Config, presets | Single build dir for Debug+Release; reproducible |
| Tests | QtTest + CTest | Already needed for Qt; no extra dependency |
| Storage | SQLite (later phase) | Embedded, transactional; secrets never stored |
| Settings (now) | QSettings INI | Zero dependencies for Phase 0 |
| Logging | In-house async logger | Needed redaction + non-blocking guarantees; ~300 lines, std-only |
| Secrets | `CredentialStore` -> Windows Credential Manager | OS-protected; DPAPI for on-disk blobs |
| Dependency management | vcpkg manifest mode (when SSH/SQLite are introduced) | Reproducible pinned builds on Windows |

## SSH library: libssh 0.11.1 (revised in Phase 3; Phase 0 had chosen libssh2)

Phase 0 picked libssh2 on paper. Phase 3 re-evaluated both libraries against the real requirements and by building
them on this machine; the decision changed. Details: [ssh/architecture.md](ssh/architecture.md).

| Criterion | libssh2 1.11.1 | libssh 0.11.1 (chosen) |
|---|---|---|
| License | BSD-3-Clause | LGPL-2.1-or-later (dynamic `ssh.dll`, relink obligation satisfied by shipping the DLL; no static linking) |
| Crypto backends | OpenSSL, mbedTLS, wincng, libgcrypt | OpenSSL, mbedTLS, libgcrypt |
| Ed25519 keys | **Only with OpenSSL** (`LIBSSH2_ED25519` is 0 in the mbedTLS backend, wincng has none) | Built in (own reference implementation), works with every backend |
| Build on this machine | OpenSSL needs Perl + NASM (NASM missing, no admin to install) | mbedTLS 3.6.2 built from source with CMake only |
| Non-blocking | `EAGAIN` loops, caller owns the socket | `SSH_AGAIN`, caller supplies the descriptor (`SSH_OPTIONS_FD`) |
| Auth | password, publickey, keyboard-interactive, agent | same, plus GSSAPI |
| Host keys | fingerprint + known_hosts API | `ssh_get_server_publickey`, SHA-256/MD5 fingerprints, public-key import (we own the trust decision) |
| PTY resize | `libssh2_channel_request_pty_size` | `ssh_channel_change_pty_size` |
| SFTP, forwarding | yes | yes (incl. native jump-host/ProxyJump support for the later phase) |
| Keepalive | `libssh2_keepalive_send` (request + reply) | only `SSH_MSG_IGNORE` (`ssh_send_ignore`); no request/reply API |
| Windows agent | none (Pageant only through a separate helper) | AF_UNIX agent sockets (`SSH_AUTH_SOCK`); **not** the OpenSSH named pipe |
| Maintenance | conservative | active; frequent algorithm updates |

**Choice: libssh with the mbedTLS backend, linked as a DLL.** The deciding facts are measured, not assumed: Ed25519 is
required for modern servers and libssh2 provides it only through OpenSSL, which cannot be built here without extra
tooling; libssh provides it with any backend. Costs we accept: LGPL (dynamic linking only), no request/reply keepalive
(TCP keepalive plus `SSH_MSG_IGNORE` instead), no named-pipe agent. All use is behind `st::ssh::SshConnection` /
`SshChannel`, so the library can be swapped.

Two build pitfalls found while integrating (scripted in `tools/libssh/build-libssh.bat`): libssh's mbedTLS backend
needs `MBEDTLS_THREADING_ALT` (otherwise `ssh_init()` fails inside `DllMain` and `ssh.dll` cannot be loaded at all),
and the static mbedTLS needs `bcrypt.lib` at link time.
## Top technical risks

1. ~~Terminal rendering throughput~~ Measured in Phase 1: parse 100-130 MB/s, full software repaint 1.3 ms (80x24)
   to 8.7 ms (200x60), see performance.md. Remaining risk: real window compositing at 4K/high DPI with many panes.
2. Correct VT emulation: validated in Phase 8b against real vim, less, nano, tmux (split/detach/attach/resize) and htop on
   a Linux OpenSSH server (Docker); their raw streams are in `tests/corpus/real` and replay to the live screens exactly.
   Still not run: vttest, mc, emacs, and programs using sixel/kitty graphics (unsupported by design).
3. libssh non-blocking behaviour: validated in Phase 3 (see ssh/architecture.md). SFTP, local/remote/dynamic forwarding
   and one- and two-hop ProxyJump chains are validated against real OpenSSH in Docker (Phase 8b, two hops in Phase 9:
   three containers on two internal networks); longer chains are covered only by the asyncssh test double.
8. ~~Debug-build flood latency~~ Resolved in Phase 9 part 1. Before: an unoptimised build parsed scroll floods at
   ~155 KB/s, Ctrl+C after a `yes` flood was answered after ~50 s in Debug and over 120 s under ASan, and one 64 KB parse
   step overran the 8 ms slice (worst GUI gap 545 ms Debug, 2551 ms ASan). Now the parse step follows the measured rate,
   the high-water mark is ~250 ms of parsing, and line feeds are cheap (ring-buffer screen, allocation-free history
   push): Ctrl+C is answered in 2.5 s (Debug), 3.6 s (ASan), 29 ms (Release), worst gap 30 / 31 / 20 ms. What remains
   bounded only by bytes is libssh's fixed 2 MB channel window plus the 1 MB staging buffer.
4. Dependency acquisition on restricted networks (Qt mirrors blocked here; mitigated by vcpkg/source builds and documentation).
5. ConPTY behavior differences across Windows 10 builds (version-gate and feature-detect).
6. Unicode: `charWidth` is a compact hand-written table and there is no grapheme-cluster segmentation or bidi/shaping,
   so ZWJ emoji and Arabic shaping are approximate. A generated width table (and possibly a shaping-aware run
   renderer) is the likely future work.
7. The session queue is unbounded; every transport must implement flow control.

# Phase 1 decisions (terminal engine)

| Decision | Choice | Alternatives considered | Why |
|---|---|---|---|
| Engine dependencies | `st_termcore`: C++20 standard library only | Qt types in the engine | Testable without Qt, reusable for SSH/ConPTY/Telnet/Serial, fuzzable, no `emit`/macro collisions (one was hit: a method named `emit`). |
| Live cell | 16-byte `Cell` with direct 32-bit colors | 8-byte cell + interned style table | Screen is 30 KB; simplicity and no style GC. Memory is addressed where it matters (history). |
| History | Packed UTF-8 + style runs in 256 KB chunks | `vector<Cell>` per line (1,346 B/line measured) | 84-101 B/line, 15x smaller, faster to append, whole-chunk eviction. 1,000,000 lines = 80 MB. |
| Combining marks | Interned cluster table, referenced from the cell | Per-row side table; storing marks inside the cell | Cells stay self-contained so scroll/insert/delete need no side-data maintenance; bounded table. |
| Parser | Explicit VT500 state machine, streaming UTF-8, sink interface with an ASCII-run fast path | Regex/string search; callback per byte | Correct across read boundaries, bounded memory, 100+ MB/s. |
| Resize | Reflow the visible primary screen; history keeps its wrapping | Reflow all history; no reflow | Reflowing 1M packed lines per resize is too slow; no reflow loses wrapped text. |
| Line identity | Stable ids (`evicted + index`) behind `LineSource` | Indices | Selections and scrolled views survive scrolling and eviction without bookkeeping. |
| Rendering | `QPainter` per-row runs with dirty-row invalidation behind `TerminalRenderer` | QOpenGLWidget / RHI / Direct2D now | Measured costs do not justify a GPU path; the interface keeps it possible. |
| Threading | Engine single-threaded; `TerminalSession` parses on the GUI thread in 8 ms slices | Parser thread per terminal | Deterministic and simple; slicing keeps the UI live; no locks. |
| Mouse/keys | Pure encode functions in the engine; Qt translation in `KeyMapper` | Encoding inside the widget | Testable, mode-dependent output in one place. |
| OSC | Titles only; OSC 52/8 ignored (Phase 9: OSC 8 recorded, opened only on Ctrl+click after confirmation) | Implement clipboard/hyperlinks | Security: no application-controlled clipboard writes or links by default. |

No Phase 0 component was rewritten. Phase 0 changes were limited to extending `MainWindow` (a placeholder
label became the terminal view), `main.cpp` (new options), the CMake target list, and `Settings` use.

# Phase 8b decisions (productivity, validation)

| Topic | Decision | Why |
|---|---|---|
| Real SSH validation | Alpine OpenSSH container per run (`tests/ssh/docker`), 127.0.0.1-only, key per run; Git for Windows sshd only as fallback | The MSYS sshd could not run a shell here; Docker gives a real Linux PTY, tmux and htop |
| Visible skips | `SKIP_REGULAR_EXPRESSION` on initTestCase skips plus a `skip_summary` fixture | A skipped suite reported as Passed hid that SSH validation never ran |
| Ctrl+C in local shells | `SetConsoleCtrlHandler(nullptr, FALSE)` before `CreateProcessW` | The inherited ignore-Ctrl+C flag reached the ConPTY shell; there is no per-child way to clear it |
| Shortcut persistence | Overrides only, keyed by stable action keys, in settings.ini; validated on load like in the editor | Defaults can evolve; a hand-edited file cannot take keys away from the terminal |
| Profile storage | Migration 6 rebuilds `terminal_profiles` and restores `sessions.profile_id` | SQLite cannot widen a CHECK; FK enforcement inside the transaction would null the references |
| Transcript source | Engine callback for rows scrolling off the primary screen | Rendered text without escape sequences, independent of scrollback size; alternate screen excluded |
| Performance targets | Written into `bench_productivity` before measuring | So a missed target is reported, not tuned away (two were missed and fixed in the product) |

# Phase 4 decisions (sessions and storage)

| Topic | Decision | Why |
|---|---|---|
| SQLite | Vendored amalgamation 3.54.1 (SHA3-256 verified), static, in third_party/sqlite | Known WAL-fix level, no DLL, reproducible |
| WAL | On for empty/own databases on local disks with a fixed SQLite; else DELETE | Safe default, foreign databases untouched |
| Threading | Connection confined to the GUI thread, synchronous | Measured ms-level operations; simpler and safer than a DB thread |
| Schema | Normalised tables, UUID identity, per-protocol 1:1 tables, no JSON blob, no placeholder columns | Future features add tables through migrations |
| Secrets | Windows Credential Manager behind CredentialStore; SQLite holds an opaque reference | No hard-coded key, no secrets in files |
| Profiles | Only font family/size, scrollback, copy-on-select, colour scheme | The engine/view support nothing else yet (Phase 8b added cursor, bell, terminal type, more schemes and logging defaults, each with engine/view support) |
| Default scrollback | 100,000 (was a fixed 1,000,000) | Lower memory per tab; configurable in the Default profile |

# Phase 9 decisions (connection features)

| Topic | Decision | Why |
|---|---|---|
| Flood latency (part 1) | Measure the parse rate per step; step = ~2 ms of work (256 B-64 KB, at most doubling per step); high-water mark = 250 ms of parsing (64 KB-4 MB), low-water a quarter | Fixed byte limits meant seconds of work on slow builds; time-based limits bound slices and drain time everywhere |
| Engine scroll cost (part 1) | Ring-buffer screen for whole-screen scrolls; history push encodes with raw pointers into reused buffers | Profiling showed each line feed cost ~11 us in Debug from rotating 24 `std::vector` rows under checked iterators, independent of width; Release also gained (2.3 -> 3.1 M lines/s) |
| Reconnect scope (part 2) | One pure policy (`ssh/Reconnect`) and one GUI scheduler shared by terminal panes, SFTP browsers and forwarding; per saved session, off by default | The three connection owners must behave identically; an unchanged default keeps existing sessions predictable |
| Reconnect in place (part 2) | Automatic attempts restart SSH inside the existing `ActiveTerminal`; manual Reconnect still builds a fresh one | Losing the screen and scrollback on every network blip would make automatic reconnect worse than none |
| Never retried (part 2) | Authentication, host-key, cancel, key-file and configuration failures stop the policy with a visible reason | Retrying them cannot succeed without the user and would hammer servers (lockouts) or train users to accept keys |
| Windows agent (part 3) | In-process loopback socket pair given to libssh with `ssh_set_agent_socket`; a bridge thread talks to the OpenSSH pipe or Pageant | libssh 0.11 only speaks to sockets; an AF_UNIX path would be reachable by other processes, and patching libssh means maintaining a fork; options in [ssh/agent.md](ssh/agent.md) |
| Agent request filter (part 3) | Only "list identities" and "sign" reach the agent, for authentication and forwarding alike | A forwarded agent must never let a server add, remove or lock keys |
| Forwarded agent channels (part 3) | Popped from libssh's message queue (`ssh_message_get`) instead of the client callback | Our libssh is built without server support, where the client callback is never dispatched; rebuilding libssh with server code only for this was not needed |
| `loopbackPair()` hardening (part 3) | Accept only the connection whose remote end is our own client socket | A local process could otherwise race into the pair that carries jump-host traffic and agent requests |
| Logon actions (part 4) | Expect/send steps per saved session; a "saved secret" step references the credential store (DB CHECK: no text) and sends only to the pane's own transport | An expect script must never store or broadcast a password |
| Highlighting (part 4) | Render-time decoration of painted rows (`RowDecorator`), PCRE2 rules validated against a 1 ms/row adversarial budget plus an 8 ms per-repaint runtime guard | No per-cell state in the engine, no history scans; slow user regexes cannot freeze the UI |
| Links (part 4) | http/https only, Ctrl+hover / Ctrl+click, confirmation with the full target; OSC 8 id in the cell's spare 16 bits | Keeps `Cell` at 16 bytes; misleading link text is exposed by the confirmation |
| Transfer resume (part 5) | Keep the `.stpart` partial on connection loss; continue only when source size and mtime match and the last 64 KiB compare equal; otherwise restart | Size and mtime alone miss a partial damaged by a crash; a tail compare is cheap and catches it (tested) |
| Drag to Explorer (part 5) | Lazy `text/uri-list` that downloads into a private temp folder when the target asks | Virtual-file (`CFSTR_FILEDESCRIPTOR`) drops need a COM data object; the lazy list works with Qt's own OLE bridge |
| Export/import (part 5) | Versioned JSON, no secrets or references, strict parser, preview, no overwrite, rules and agent forwarding off on import | An export is shareable; an import is untrusted input |
| Hashed known_hosts (part 5) | Own SHA-1/HMAC (std-only `st_security`) to match `|1|` entries | The trust store must stay free of Qt and TLS libraries; HMAC-SHA1 here is a lookup, not a security boundary |
| libssh window (part 1) | Not patched | `WINDOW_DEFAULT` (2 MB) is compile-time in libssh 0.11; patching the vendored build for a smaller or dynamic window is not justified now that 2 MB drains in about 1 s even in Debug |

# Phase 11 decisions (review fixes and release)

| Topic | Decision | Why |
|---|---|---|
| Wait-step matching | Incremental `OutputMatcher` with byte-wise literals and per-piece regular expressions, plus a runtime budget | Re-searching a 64 KiB window per chunk cost 40-89 % of flood throughput (measured); a regex that cannot keep up must stop visibly rather than slow the terminal, like the highlighting guard |
| Secret prompts | Sticky per-pane state ended only by Enter, Ctrl+C or Ctrl+D | A prompt echoing asterisks stopped being recognised after one key, so the rest of a password was broadcast and recorded |
| Device names | Refuse the union of what this Windows build and older ones treat as devices | Measured on 10.0.26300: folder paths never open devices any more, bare names still do; Windows 10 could not be checked |
| Preferences | settings.ini only | Default-constructed `QSettings` wrote the registry, ignored `SECURETERMINAL_HOME` and let tests touch the user's registry |
| Install tree | Explicit list of files instead of windeployqt's output | windeployqt adds modules and plugins the program never loads (Network, Svg, TLS, D3D compiler, vc_redist) |
| MSI scope | Dual-purpose package defaulting to per user | A `perUser` package kept `C:\Program Files` and failed without elevation (measured); Windows Installer redirects Program Files only for dual-purpose packages |
| WiX version | 5.0.2 (MS-RL), installed as a local .NET tool | No licence acceptance step; local tool path keeps the host clean |
| Reproducibility | `/Brepro` for Release | Two builds of one commit give identical binaries; archive differences are metadata only |
| Signing | Optional step with a certificate thumbprint | No certificate exists; keys never belong in the repository. Phase 13: the owner decided releases are not code-signed (non-commercial project); the step stays for anyone who signs their own build, and the documents explain unsigned downloads and SHA-256 checks |

# Phase 13 decisions (1.0.0-rc3)

| Topic | Decision | Why |
|---|---|---|
| Closing the socket after `ssh_disconnect` | `SshConnection::disconnect` keeps closing the socket itself, now through `net::closeSocketChecked`: it first asks Windows whether the handle is still a socket (`getsockopt SO_TYPE`); if not (`WSAENOTSOCK`), nothing is closed, a warning without data is logged and `SshConnection::doubleCloseCount()` goes up | libssh **0.11.1** (the version built and shipped) never closes a descriptor handed over with `SSH_OPTIONS_FD`, neither in `ssh_disconnect` nor in `ssh_free`, so one socket leaked per closed connection (Phase 12 soak). `test_ssh_integration::libsshLeavesAHandedOverSocketOpen` checks exactly that on the library and fails when a future libssh closes it; then the close here must be removed, because a second close could hit a handle that was meanwhile given to another socket (the check narrows that window but cannot close it) |
| Generated key container | Keep libssh's (aes128-cbc, bcrypt 16 rounds); say so in the dialog and the guide with `ssh-keygen -p -a 100 -f <file>` | Writing our own OpenSSH key container would be new cryptographic code; re-encryption with OpenSSH is one command and was verified to keep working with SecureTerminal ([ssh/keys.md](ssh/keys.md)) |
| Unsaved remote edits | Never deleted without a decision: a question at close, a manifest for the next start | rc2 deleted changes that were not uploaded when the browser closed ([sftp/remote-editing.md](sftp/remote-editing.md)) |
| First tab without a shell | A failed local-shell pane with the error and a shell chooser; the loopback demo only on request | rc2 showed a canned "$ echo hello" that looked like a working shell |

# Phase 14 decisions (1.0.0)

| Topic | Decision | Why |
|---|---|---|
| Smallest console | The pseudoconsole gets at least two rows, whatever the pane's size | With one row, the console host of Windows Server 2022 threw typed input away after the pane grew again (116 of 120 runs; 0 of 640 with two rows). The fix belongs in the product: a user can make a pane that small ([windows/conpty.md](windows/conpty.md)) |
| Replacing local files | `ReplaceFileW` on a user-only temporary, access list compared afterwards; a copied list and a rename as the fallback | A rename gave the file its folder's rights (a user-only file became readable by others); `ReplaceFileW` also keeps attributes and encryption, and the old content stays until the new one is complete |
| A partial upload that cannot be narrowed | Start again in a 0600 temporary | Continuing would put the new content of a private file where other accounts can read it |
