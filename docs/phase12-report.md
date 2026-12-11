# Phase 12 report: 1.0.0-rc2

Phase 12 in seven parts: rc1 defects (Part 1), the application on a real display (Part 2), crash records and a soak test
(Part 3), SSH key generation and public-key upload (Part 4), editing remote files (Part 5), libssh/mbedTLS with CFG and
CET (Part 6), version 1.0.0-rc2 and verification (Part 7). Commits: `88ad135` (Part 1), `63efa0c` (2), `910a7df` (3),
`c55f5b2` (4), `72129f3` (5), `ecafaf3` (6), and the Part 7 commits. Logs referenced below are in `build/p12/` (not
checked in).

Machine: Windows 11 (10.0.26300), MSVC 14.44, Qt 6.8.3, libssh 0.11.1 / mbedTLS 3.6.2, Docker Desktop with the Linux
test containers (`securet-keepalive` kept running, `ST_TEST_DOCKER_OFFLINE=1`), monitor at 125 %.

**Deviation from the instructions.** Parts 4 and 5 were written while the Part 3 soak runs were still open (the soak
needed several hour-long runs). They were committed in order, after the full Debug suite passed on the combined tree.
Because the three parts share files, the commits were made by staging each part's hunks; the first attempt produced
intermediate commits that did not build (hunks placed a few lines off). That was found by building each intermediate
commit from scratch in its own worktree, the commits were redone, and `910a7df` (670/670 targets) and `c55f5b2`
(689/689) were built again from scratch before Part 6 (`build/p12/wt-*-build.txt`). The final tree of Part 5 is byte-
identical to the tree that was tested. The suites of Parts 3 and 4 ran on the combined tree, not on each intermediate
commit.

## Targets written before measuring

| # | Part | Target |
|---|---|---|
| R1 | 1.3 | A macro waiting for the ordinary prompt regex keeps >= 90 % of the same round's no-macro flood throughput in every run |
| R2 | 1.3 | Its mean ratio is within 2 points of (or above) the literal wait's mean in the same rounds |
| R3 | 1.3 | The prefilter changes no match result (>= 10,000 random cases) |
| M1-M3 | 1.3 | Phase 11's targets still hold (gap <= 100 ms, literal >= 90 %, slow regex stopped by the budget) |
| S1 | 3.2 | Soak, minutes 10-60: private bytes slope <= 4 MB/h and max(50-60) - max(10-20) <= 8 MB |
| S2 | 3.2 | Kernel handles: slope <= 30/h and max difference <= 30 |
| S3 | 3.2 | GDI objects: slope <= 10/h and max difference <= 10 |
| S4 | 3.2 | USER objects: slope <= 10/h and max difference <= 10 |
| S5 | 3.2 | No crash; all 12 panes connected (or reconnecting) at the end; every loop ran without stopping |

R1-R3 and S1-S5 were written into `build/p12/notes.md` before the first measurement of each.

## Part 1: rc1 defects

* **Checksum lists**: `tools/sha-list.ps1` writes `SHA256SUMS.txt` and `stage-files.sha256` as ASCII, LF, no BOM and
  checks them itself (BOM, CR, line format, every hash); `release.ps1` also runs GNU `sha256sum -c --strict` when present.
* **ASan count**: the Phase 11 report said 22/22 where CTest ran 24 entries: the 22 named suites plus the
  `skip_summary_reset` and `skip_summary` fixtures CTest adds to every selection. The report row was corrected.
* **Installed documents**: docs are installed with the repository layout; links from the installed `docs/README.md` to
  `SECURITY.md` resolve (`test_user_docs::installedDocumentLinksResolve`).
* **Flood cost of a regex wait** (open item 5): `OutputMatcher` extracts literals every match must contain and skips
  pieces without them. Before: regex wait 87.7-93.2 % of the no-macro throughput (literal 92.7-96.1 %). After (Release,
  3 rounds): regex 94.4-100.3 %. Matcher cost: regex 0.53-0.59 ms/MiB with the prefilter, 0.68-0.77 without.
  R3: `test_output_matcher`, 16,000 random rounds, no difference. M2 measured once at 89.2 % for the literal wait in a
  noisy round; re-measured in Part 7 (below).

## Part 2: the application on a real display

* **Every UI suite on the windows platform** (35 CTest entries that set `QT_QPA_PLATFORM`): rc1 27 passed, 8 failed.
  Six failures were the harness (the first window of a process started through `execute_process` stays hidden;
  `tests/unit/first_show.cpp` spends that on a 1x1 window), one a product defect (stray pixels next to a glyph: text
  runs are now clipped to their cells; rendering cost 80x24 1.12-1.13 ms, 200x60 10.35-10.83 ms, 50 highlight rules
  12.0-12.5 ms), one a measurement (`processEvents` gap 1469 ms once; the test now measures a 1 ms timer gap). After:
  40/40 passed (QtTest 616).
* **Gallery** (`tools/gallery.ps1`, `st_gallery`): the real main window and every dialog, dock and bar, at 100, 150 and
  200 % in light and dark, 38 entries plus 30 tab pages per run, 0 problems; every image was looked at. 23 findings
  were fixed (table below).
* **Dialog checks** (`test_dialog_checks`, `_150`): fits 1366x768 at 100 % and 150 % (windows platform), no duplicate
  mnemonics, every control reachable with Tab in a sensible order and named, Esc closes. rc1: 13 of 32 dialogs passed
  on the offscreen platform. Now 34/34 at both scales on the windows platform (`build/p12/dc-win-rc2b.txt`).
* **rc1 items**: tab titles show the program name (full path in the tooltip); the first start shows a hint in the empty
  Sessions panel and a tool bar with the common commands; terminal padding (default 4 px, Options); the scroll bar
  takes the terminal's colours.

### Gallery findings (before/after images in `build/p12/`)

| # | Finding | Fix | Before | After |
|---|---|---|---|---|
| 1 | Terminal text touches the left edge | 4 px padding, Options > Terminal padding | gallery-before/light-100/main-window.png | gallery-after2/light-100/main-window.png |
| 2 | Light scroll bar beside the dark terminal | scroll bar in the terminal's colours | gallery-before/dark-100/main-window.png | gallery-after2/dark-100/main-window.png |
| 3 | First start: empty Sessions panel, tool bar with only "+" | hint, main tool bar, "+ Add Button" | gallery-before/light-100/main-window-first-run.png | gallery-after2/light-100/main-window-first-run.png |
| 4 | Passphrase prompt shows "/" in the key path | native separators | gallery-after1/light-150/passphrase-prompt.png | gallery-after2/light-150/passphrase-prompt.png |
| 5 | Keyboard-interactive asked one prompt per dialog | all prompts of a round in one dialog | gallery-before/light-150/keyboard-interactive-prompt.png | gallery-after2/light-150/keyboard-interactive-prompt.png |
| 6 | SFTP Owner column "0:48211004" | long name used only in the full `ls -l` shape | gallery-before/light-100/sftp-browser.png | gallery-after2/light-100/sftp-browser.png |
| 7 | Transfer progress invisible at 1 % | the delegate draws the percentage | gallery-before/light-100/sftp-browser.png | gallery-after2/light-100/sftp-browser.png |
| 8 | ZMODEM file question shows "/" | native separators | gallery-before/light-150/zmodem-file-question.png | gallery-after2/light-150/zmodem-file-question.png |
| 9 | Port Forwarding dock squeezed beside SFTP | bottom docks tabified | gallery-before/light-100/forwarding-dock.png | gallery-after2/light-100/forwarding-dock.png |
| 10 | "Dynamic SOCKS" cut off | column sized to contents | gallery-after1/light-100/forwarding-dock.png | gallery-after2/light-100/forwarding-dock.png |
| 11 | Profiles: disabled Font box shows "8514oem" | shows the font actually used | gallery-before/light-150/profiles.png | gallery-after2/light-150/profiles.png |
| 12 | Profiles, Highlighting: columns cut off | sized to their headers | gallery-after/light-150/profiles--highlighting-links.png | gallery-after2/light-150/profiles--highlighting-links.png |
| 13 | Options opened 372 px wide with a scroll bar | opens at its content size | gallery-after1/dark-150/options.png | gallery-after2/dark-150/options.png |
| 14 | About: folders broken after "C:" | wide enough for the longest value | gallery-before/light-150/about.png | gallery-after2/light-150/about.png |
| 15 | Macro editor: "Timeout / pause (ms)" header cut | column sized to contents | gallery-before/light-150/macro-editor.png | gallery-after2/light-150/macro-editor.png |
| 16 | Macros and Buttons: no Close button | Close button | gallery-before/dark-150/macro-manager.png | gallery-after2/dark-150/macro-manager.png |
| 17 | OpenSSH import path with "/" | native separators | gallery-before/light-100/openssh-import.png | gallery-after2/light-100/openssh-import.png |
| 18 | Session editor opened at the General page's size | largest page's size | gallery-after/light-150/session-editor-ssh--connection.png | gallery-after2/light-150/session-editor-ssh--connection.png |
| 19 | Dark theme: dark-red warnings hard to read | colours by scheme | gallery-after/dark-150/session-editor-telnet--connection.png | gallery-after2/dark-150/session-editor-telnet--connection.png |
| 20 | Tab title shows the full executable path | file name, full title in the tooltip | test_first_run_ui | same |
| 21 | Generate SSH Key with a result: 431 px minimum height at 150 % (screen 425) | content scrolls, buttons stay | dc-win-rc2.txt | dc-win-rc2b.txt, gallery-p7/dark-200/key-generator-result.png |
| 22 | Generate SSH Key: duplicate mnemonics &f and &s | Cop&y Fingerprint, Saved sessi&on | dialog checks (Part 4) | gallery-p7/light-150/key-generator-result.png |
| 23 | Options: editor field without accessible name | named | gate-debug.txt | gate-debug-rerun.txt |

## Part 3: crash records and soak

* **Crash records** (`platform/windows/CrashHandler`): minidump plus a short text record in the log folder, nothing sent;
  the next start reports the newest record once. `test_crash_handler`: 8 passed; the four crash kinds (access violation,
  C++ exception, abort, pure call) end within 0.5-1.4 s, minidumps 136-149 KB, a marker typed into a terminal was found
  in neither the text records nor the minidumps.
* **Soak** (`tests/soak`, 60 minutes, Release code, windows platform, 12 panes, reconnects, splits, tabs, SFTP and macro
  loops):

| Run | S1 private bytes | S2 handles | S3 GDI | S4 USER | S5 |
|---|---|---|---|---|---|
| soak1 (rc1 code + crash handler) | 5.72 MB/h **missed** | 30.35/h **missed** | met | 0.92/h met | met |
| soak2 (SSH socket fix) | 5.04 MB/h **missed** | 7.73/h met | 4.84/h met | 1.94/h met | met |
| soak2, history 500 lines (same time) | 5.76 MB/h **missed** | 38.81/h **missed** (one step of +24 at minute 43, flat otherwise) | 0 met | 4.20/h met | met |
| **soak3** (both fixes, history 500, judged) | **1.54 MB/h**, max diff 1.09 MB, met | 0.11/h met | 0 met | 0.85/h met | 12/12, 60 up, 59 down, 179 macros, 58 reconnects, 20 splits, 59 tabs, 0 loop problems |
| soak3, default 100,000-line history (same time) | 2.22 MB/h met (history 817 -> 17,180 lines) | 0.11/h met | 0 met | 0.39/h met | met |

  Two leaks were found and fixed in the product: (1) libssh 0.11 never closes a socket handed over with
  `SSH_OPTIONS_FD`, so every closed SSH connection kept one (`test_ssh_integration`: 216 -> 246 handles over 30
  connections before, 215 -> 215 after); (2) `TerminalTransfer` kept the buffer of a temporary when remembering the last
  16 bytes of output (Qt 6 `right()` on an rvalue), so every pane held a buffer the size of all output it ever received
  (`test_xfer_ui`: 4,039,817 bytes before, 46 after about 4 MB). The second was found with single-activity soaks (growth
  even with output only), a heap census and a CRT allocation hook (`st_soak --heap-stats`, `--alloc-stacks`).

## Part 4: SSH keys

Tools > Generate SSH Key (Ed25519 default, RSA 3072/4096), OpenSSH format, passphrase unless declined after a warning,
`CREATE_NEW` with a protected user-only DACL, fingerprint and public key with Copy; append-only upload to
`~/.ssh/authorized_keys` over SFTP; switching the saved session to the new key. Security review:
[ssh/keys.md](ssh/keys.md). Tests: `test_authorized_keys`, `test_keygen` (incl. Windows' own `ssh-keygen -y`),
`test_keys_docker` 11 passed (the server's `ssh-keygen` reads every key and not without the passphrase; the file after
an install is the old bytes plus one line; login with the new key). Measured: libssh writes aes128-cbc with bcrypt and
16 rounds (open item); RSA 4096 generation 8.4 s in Debug.

## Part 5: editing remote files

"Edit" in the SFTP browser: private user-only folder, the editor from Options or the `.txt` program, started with
`CreateProcessW` and one argument, save detection, remote change check, upload through a temporary name and a rename.
All SFTP overwrites now keep the file's permission bits and use OpenSSH's atomic `posix-rename`. Design and limits:
[sftp/remote-editing.md](sftp/remote-editing.md). Tests: `test_editor_launcher` 13 passed (one argument for names with
`& ^ % ! ( ;` and `-x`; a `.bat` is not run), `test_remote_edit_docker` 7 passed (mode 750 kept, hostile names refused,
remote change asks, a connection cut during a 192 MiB upload leaves the server file intact and the upload is repeated).

## Part 6: libssh and mbedTLS with CFG and CET

`tools/libssh/build-libssh.bat D:\toolchain\deps\src D:\toolchain\deps-cet`: both archives matched the SHA-256 values
in `THIRD-PARTY-NOTICES.txt` (libssh `14b7dcc7...1c1b79`, mbedTLS `8b54fb9b...85ccdca`; these were recorded in Phase 11
and were not compared with the publishers' pages, because this phase had no network access). Nothing under
`D:\toolchain\deps` changed (0 files newer than the phase start). Every SSH, SFTP, forwarding and agent suite against the
new `ssh.dll`: 20 suites, 22/22 CTest entries, QtTest 357 passed, 0 failed, 0 skipped (`p6-ssh-suites.txt`).

| File | ASLR | High-entropy VA | DEP | CFG | CET | Signed |
|---|---|---|---|---|---|---|
| ssh.dll (D:\toolchain\deps, rc1) | yes | yes | yes | yes | **no** | no |
| ssh.dll (D:\toolchain\deps-cet, rc2) | yes | yes | yes | yes | yes | no |

Shipped tree of 1.0.0-rc2 (`tools/hardening-report.ps1` on `build-release/stage`, `build/p12/hardening-rc2.md`): every
file (securet.exe, ssh.dll, the Qt DLLs and plugins, the MSVC runtime) has ASLR, high-entropy VA, DEP, CFG and CET
compatibility; securet.exe and ssh.dll are unsigned, Qt and the runtime are signed by their publishers. rc1 lacked CET
only in ssh.dll.

## Part 7: verification

Version 1.0.0-rc2 (`b4bdd1f`). User guide: key generation and upload (`docs/user/ssh-keys-agent.md`), remote editing
(`docs/user/sftp.md`), crash records (`docs/user/troubleshooting.md`); CHANGELOG, README, SECURITY.md and the
architecture pages updated. `test_user_docs` now also checks that the guide names the key dialog's buttons, the SFTP
context-menu items, the Options field and the crash record files as the program shows them, and that
`ssh/keys.md`, `sftp/remote-editing.md` and `windows/crash-records.md` are linked.

| Run | Command | Result |
|---|---|---|
| Debug, full suite, Docker running | `ctest --preset debug` | **93/93** in 1,091 s; QtTest over 85 suites: 1,562 passed, 0 failed, 2 skipped, 2 XFAIL (`final-debug.txt`) |
| Release, full suite, Docker running | `tools/release.ps1` from the clean commit `b4bdd1f` (ctest -C Release) | **93/93**; QtTest over 85 suites: 1,562 passed, 0 failed, 2 skipped, 2 XFAIL (`final-release.txt`) |
| werror Debug / Release | `cmake --build --preset werror` / `werror-release` | 565/565 targets each, 0 warnings, 0 errors (`final-werror-*.txt`) |
| ASan, every suite touched in Phase 12 | `ctest --preset asan -R ...`: `test_output_matcher`, `test_user_docs`, `test_dialog_checks`, `test_dialog_checks_150`, `test_tab_title`, `test_first_run_ui`, `test_view`, `test_highlight`, `test_renderer`, `test_ssh_integration`, `test_session_behaviour_docker`, `test_sftp_service`, `test_sftp_ui`, `test_ssh_docker`, `test_sftp_resume_docker`, `test_crash_handler`, `test_xfer_ui`, `test_authorized_keys`, `test_keygen`, `test_keys_docker`, `test_editor_launcher`, `test_remote_edit_docker`, `test_options_ui`, `test_settings`, `test_sshdialogs`, `test_forwarding_ui`, `test_profiles_ui`, `test_macro_ui`, `test_session_ui`, `test_workspace_ui`, `test_sftp_pure` and the four fuzz replays | 37 CTest entries (35 named plus the two skip-summary fixtures) in 475 s: 36 passed; `test_crash_handler` failed its two access-violation cases because AddressSanitizer takes access violations before any application handler (verified by running the ASan `securet.exe` directly: ASan's own report of the deliberate null write, exit code 1; with `ASAN_OPTIONS=handle_segv=0` the handler wrote both files). The test now sets that option in the ASan build; rerun 8/8 passed. QtTest over 31 suites: 548 passed, 0 failed, 0 skipped; no AddressSanitizer report in any log (`final-asan.txt`, `final-asan-crash.txt`) |
| Fuzz replays | `fuzz_parser_replay`, `fuzz_telnet_replay`, `fuzz_xmodem_replay`, `fuzz_zmodem_replay` | passed in the Debug, Release and ASan runs |
| SSH, SFTP, forwarding and agent suites against the CFG/CET `ssh.dll` | 20 suites (Part 6) | 22/22 entries, QtTest 357 passed |
| Dialog checks on the windows platform | `test_dialog_checks`, `_150` with `ST_UI_TEST_QPA=windows` | 34/34 at 100 % and at 150 % (`dc-win-rc2b.txt`) |
| Release artifacts | `tools/release.ps1` | stage 29 files, every import resolves; ZIP holds exactly the staged files; MSI (WiX 5.0.2) and SBOM; `SHA256SUMS.txt` and `stage-files.sha256` LF, no BOM, 32 hashes re-checked and `sha256sum -c --strict` passes; ZIP `4be571fd...c2c71a`, MSI `6630e80f...012b36`, SBOM `2040cb80...d49301`; unsigned |
| MSI | `tools/test-msi.ps1 -PreviousMsi build\p12\rc1-dist\SecureTerminal-1.0.0-rc1-x64.msi` | **31/31** checks (`build/p12/msi/results.txt`): 0.9.0 test version -> rc2 upgrade, downgrade refused, then the real rc1 MSI installed and upgraded in place to rc2 (one Apps entry, registry value 1.0.0-rc2, installed tree equals the staged tree, `--smoke-test` exit 0 before and after), uninstall removes everything and keeps user data; not elevated; nothing left installed |

Skips in every full run: `test_localshell::realVimWhenAvailable` (vim.exe not installed) and
`test_localshell::pwshWhenInstalled` (PowerShell 7 not installed). Expected failures: the two lrzsz X/YMODEM EOT checks
in `test_xfer_docker` (Phase 10). Test count growth since Phase 11: 82 to 93 CTest entries (`test_output_matcher`,
`test_dialog_checks`, `test_dialog_checks_150`, `test_tab_title`, `test_first_run_ui`, `test_crash_handler`,
`test_authorized_keys`, `test_keygen`, `test_keys_docker`, `test_editor_launcher`, `test_remote_edit_docker`), 1,356 to
1,562 QtTest functions and rows.

### Measured numbers against the targets

| Target | Measured | Result |
|---|---|---|
| R1 prompt-regex wait >= 90 % | 92.5-95.5 % (final, Release, 3 rounds; `bench-p7-prompt.txt`) | met |
| R2 regex mean within 2 points of the literal mean (or above) | regex 93.7 %, literal 91.9 % | met |
| R3 prefilter changes no result | 16,000 random rounds, no difference | met |
| M1 gap <= 100 ms | 14.5 ms worst over both final runs | met |
| M2 literal >= 90 % | 91.1-93.0 % (the 89.2 % round of Part 1 was not repeated) | met |
| M3 slow regex stopped by the budget | stopped with the message in all 3 rounds, flood continued | met |
| S1-S5 soak | soak3: 1.54 MB/h, 0.11 handles/h, 0 GDI, 0.85 USER/h, all loops ran (soak1 and soak2 missed S1/S2 before the two leaks were fixed; table in Part 3) | met |

## Everything downloaded in Phase 12

Nothing. No network access was used. Docker images came from the local layer cache (`ST_TEST_DOCKER_OFFLINE=1`); WiX
5.0.2 was already in `build\tools\wix`.

Other changes to the machine: `D:\toolchain\deps-cet` created by the dependency build (`D:\toolchain\deps` unchanged);
test containers created and removed by the tests and soak runs (one container left by a soak run that had to be
stopped was removed with `docker rm -f`); MSIs installed and uninstalled for the tests (nothing left installed); private
temporary folders under `%TEMP%` created and removed by the tests.

## What was not done

* **Signing**: no certificate; every artifact is unsigned.
* **Upstream check of the dependency archives**: their hashes match the values recorded in Phase 11, but were not
  compared with the publishers' pages (no network access in this phase).
* **A CI run**: no remote; the workflow was not run.
* **Each part's suites on its own commit**: Parts 3-5 were tested on the combined tree; their intermediate commits were
  only built (see the deviation note at the top).
* **Manual checks**: a screen reader pass (accessible names are checked automatically, not with Narrator or NVDA), a
  physical high-DPI monitor (the gallery scales a 125 % monitor to 100/150/200 %), real serial hardware, the real
  Windows OpenSSH agent and Pageant, a Defender scan of the installed application.
* **A longer soak**: one hour on this machine; with the default 100,000-line history and one line per second a pane
  reaches its history limit only after about 28 hours, so the plateau of a default profile was not observed.

## Open items

1. LGPL "corresponding source" for distributed binaries (ship the libssh/Qt source archives or a written offer): still
   open from Phase 11.
2. Code-signing certificate and time-stamp policy; then sign `securet.exe`, `ssh.dll` and the MSI. *(Withdrawn in Phase 13: the owner decided that SecureTerminal releases are not code-signed; see SECURITY.md.)*
3. Pin the workflow's actions to commit SHAs and run CI once a remote exists.
4. Generated keys use libssh's fixed container encryption (aes128-cbc, bcrypt with 16 rounds), weaker than current
   `ssh-keygen` defaults; libssh offers no option. Users can re-encrypt with `ssh-keygen -p -a 100`.
5. History memory: `Scrollback` keeps one 8-byte `LineRef` per line in a `std::deque`, which MSVC allocates as one
   16-byte heap block per two lines (seen in the heap census as the growing count of 16-byte blocks while history
   filled). A ring buffer would reduce the per-line overhead; not measured in detail.
6. Remote editing compares size and modification time in seconds: a change on the server within the same second that
   keeps the size is not detected; changes not yet uploaded are lost when the SFTP browser closes.
7. soak2's history-capped run showed one step of +24 kernel handles at minute 43 (flat before and after; the other
   process showed a GDI step at the same minute). It did not recur in soak3; its cause was not identified.
8. rc1 and rc2 share the numeric MSI version 1.0.0 (Windows Installer has no pre-release field), so Apps shows "1.0.0"
   for both; the upgrade works because the package allows same-version upgrades.
9. Earlier items stay: T8 over Telnet (Phase 10), lrzsz X/YMODEM EOT, the Defender false positive on a test binary, ZIP
   and MSI not bit-reproducible.

## Still needed before 1.0.0 final

* A code-signing certificate and a signed release (open item 2; withdrawn in Phase 13, releases are not signed), and the
  LGPL source decision (open item 1).
* One CI run on a real remote with pinned actions, including the Docker suites.
* The manual checks listed above, at least a screen reader pass over the main window and the dialogs and one physical
  high-DPI monitor.
* A long soak (8-24 hours) with default profiles, and a decision on the history memory overhead (open item 5).
* A decision on the generated keys' encryption strength (open item 4).
* Version 1.0.0 without the pre-release label, the CHANGELOG entry, and a release from a clean commit as in this phase.
