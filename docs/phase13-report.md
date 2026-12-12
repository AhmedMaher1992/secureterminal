# Phase 13 report: 1.0.0-rc3

Phase 13 is the first public release candidate and is fixes-only: the rc2 review items (Parts 1 and 2), accessibility,
unsigned releases, the LGPL sources archive and a malware scan (Part 3), publication on GitHub with CI (Part 4), and
version 1.0.0-rc3 with verification, a three-hour soak and a draft pre-release (Part 5). Commits on `main`: `75e5bb7`
(Part 1), `d83bd4b` (Part 2), `6787538` (Part 3), `b0471f5`, `f0b55ee`, `e6d3c6d` and the CI fixes `be8b41a`, `e1cdf90`,
`c3636fb`, `4fcfb07` (Part 4), `8549709` (version), `1aa3e5c`, `ff3b8ad`, `a491dc4`, `11a1c84` and this report (Part 5).
Logs referenced below are in `build/p13/` (not checked in).

Machine: Windows 11 (10.0.26300), MSVC 14.44, Qt 6.8.3, libssh 0.11.1 / mbedTLS 3.6.2 (the CFG/CET build of Phase 12),
Docker Desktop with the Linux test containers (`securet-keepalive` kept running, `ST_TEST_DOCKER_OFFLINE=1`), monitor at
125 %.

**Commit hashes.** Part 4 rewrote the author and committer e-mail of every commit before the first push (owner's
decision), so every commit before Part 4 has a new hash. Trees, messages and dates are unchanged (checked for all 42
commits before the push). The rc2 commit the review refers to, `6bcf829`, is now **`f0e98de`**; the rc2 version commit
`b4bdd1f` is `fb3dc92`. The full mapping is at the end of this report; the 32 hashes cited in the docs and CHANGELOG
were replaced.

## Targets written before measuring

| # | Part | Target |
|---|---|---|
| H1 | 2.5 | Replace the `std::deque<LineRef>` history index only if its overhead beyond the 8-byte `LineRef`, at a full default history (100,000 lines), is >= 4 bytes per line or >= 25 % of an empty line's cost |
| H2 | 2.5 | If replaced: index cost at the plateau <= 8.5 bytes per line |
| H3 | 2.5 | If replaced: an empty line <= 20 bytes in total, an 80-column ASCII line <= 100 bytes |
| H4 | 2.5 | No slowdown: push throughput (B, C), resize reflow (G), D, the search benchmark and the flood benchmark each within 5 % of before or better (medians, same build) |
| S1 | 5 | Soak, minutes 50-180: private bytes slope <= 4 MB/h and max(last 10 min) - max(first 10 min of the window) <= 8 MB |
| S2 | 5 | Kernel handles: slope <= 30/h and that difference <= 30 |
| S3 | 5 | GDI objects: slope <= 10/h and <= 10 |
| S4 | 5 | USER objects: slope <= 10/h and <= 10 |
| S5 | 5 | No crash; all 12 panes connected (or reconnecting) at the end; every loop ran without stopping |

H1-H4 were written into `build/p13/notes.md` before the first measurement of Part 2.5; S1-S5 before the soak.

## rc2 review items and their failing-first tests

"rc2" below means the tree of `f0e98de` (formerly `6bcf829`) with only the new tests added; for Part 2 the tree of the
Part 1 commit, whose code in those areas is identical to rc2. Tests that need an interface that rc2 does not have (they
do not compile against rc2) are marked "rc3 only"; for those items another test is the failing-first one.

### Part 1: remote editing and uploads

| Item | Test | rc2 | rc3 |
|---|---|---|---|
| 1.1 an upload that replaces a file never exposes the new content to other accounts | `test_remote_edit_docker::uploadTemporaryIsNeverReadableByOthers` (a root probe in the container stops the upload when the temporary appears; second account `nobody`) | **FAIL**: `644 READABLE` | PASS: `600 DENIED`; a new file still 644 |
| | `test_remote_edit_docker::cutConnectionLeavesNoReadableTemporary` (the probe kills the SSH session half-way) | **FAIL**: `644 READABLE` | PASS: leftover 600 and unreadable; the retried upload keeps mode 600 and leaves no temporary |
| 1.2 unsaved remote edits are never deleted silently | `test_remote_edit_docker::shutdownKeepsChangesThatWereNotUploaded` | **FAIL**: the edited file was deleted with the browser | PASS |
| | `closeAsks*`, `applicationCloseAsksFirst`, `recoveredAfterAKill`, `discardedRecoveredFilesAreRemoved` | rc3 only | PASS |
| 1.3 the remote-changed question survives what happens while it is open | `remoteChangedQuestionSurvivesTheBrowserClosing` | **FAIL**: crash, access violation (exit -1073741819) | PASS |
| | `remoteChangedQuestionSurvivesTheConnectionEnding` | **FAIL**: two uploads (expected one), the first over the newer server version | PASS: asked again, one upload |
| | `remoteChangedQuestionSurvivesTheFileBeingDropped` | rc3 only | PASS |
| 1.4 `launchEditor` refuses scripts and relative paths | `test_editor_launcher::scriptsAndRelativeProgramsAreRefused` (`.cmd`, `.bat`, `EDITOR.CMD`, `editor.exe.cmd`, `.com`, with every name of `probeReceivesExactlyTheFile`) | **FAIL**: 24 rows; cmd.exe ran the scripts, and for the name `a & b ^ c ...` also tried to run `b`. The `.com` rows passed (CreateProcessW refused a text `.com`) | PASS |
| | `relativeOrNonExecutableProgramsAreRefused` | passed on rc2 (the files were not found) | PASS |
| 1.5 stale-folder clean-up never follows a junction, skips other users' folders | `test_editor_launcher::staleFolderCleanupNeverFollowsJunctions` (junction named like an edit folder and a junction inside a stale folder, both to a folder with a canary) | **FAIL**: canary deleted through the junction | PASS |

`test_editor_launcher` on rc2: 20 passed, 25 failed; rc3: 46 passed. `test_remote_edit_docker` on rc3: 19 passed, plus
`applicationCloseAsksFirst` (20).

**Resume and download paths (1.1).** A resumed upload that replaces a file narrows its partial to 0600 before writing
more (`SftpService` resume path); this change has **no test of its own** (the resume suite `test_sftp_resume_docker`
passes, but does not check the mode). Downloads: the local `.stpart` is created in the destination folder and inherits
that folder's permissions, the same as the finished file, so it is never more open than the result; when a download
replaces an existing local file, the new file gets the folder's inherited permissions, not those of the file it replaced.
That is recorded as an open item, not changed.

### Part 2: other rc2 review items

| Item | Test | rc2 | rc3 |
|---|---|---|---|
| 2.1 a failed first shell shows the error and a way to another shell; `--shell cmd.exe` etc. resolve like the short names | `test_startup` (new; runs `securet.exe`): `missingShellShowsTheErrorInsteadOfTheDemo`, `exeNamesResolveLikeTheShortNames(cmd.exe, powershell.exe, pwsh.exe, CMD.EXE)` | **FAIL** 5 of 7: every case started the loopback demo ("unsaved") | PASS 7/7 |
| | `test_first_run_ui::failedShellOffersOtherShells` | rc3 only (the shell chooser is new) | PASS |
| 2.2 crash records: worker thread, stack overflow, two threads; newest 10 kept | `test_crash_handler::threadAndStackCrashes(worker-access-violation, stack-overflow, worker-stack-overflow, two-threads)`, `onlyTheNewestTenRecordsAreKept` | **FAIL** 5: no thread line, no stack-overflow record, 13 pairs kept | PASS 13/13 |
| 2.3 a second close of the SSH socket is detectable | `test_sshlib::closeSocketCheckedDetectsADoubleClose` | rc3 only (new function) | PASS |
| | `test_ssh_integration::libsshLeavesAHandedOverSocketOpen` (guard on the library: fails when a future libssh closes the socket itself) | passes by design (libssh 0.11.1: open after connect, after `ssh_disconnect` and after `ssh_free`) | PASS; `doubleCloseCount() == 0` |
| 2.4 the key container's strength is stated; re-encryption works | `test_keygen::dialogGeneratesAndRefusesExistingFiles` | **FAIL**: the result does not say `aes128-cbc` | PASS |
| | `test_user_docs::phase13ChangesAreDocumented` | **FAIL**: the guide lacks `aes128-cbc` / `ssh-keygen -p -a 100` | PASS |
| | `test_keys_docker::reencryptedKeyStillLogsIn` (generate, `ssh-keygen -p -a 100`, log in) | a verification, passes on rc2: after re-encryption `aes256-ctr bcrypt 100`, login works | PASS |
| 2.5 history memory | `test_scrollback::lineIndexCostsAboutEightBytesPerLine` (Debug) | **FAIL**: index 61.6 bytes per line | PASS: 6.7-7.7 |

Found while testing 2.2: a stack overflow on a worker thread left **no** record at all (the thread had no stack left
for the handler). Every thread now gets a 16 KiB stack guarantee through a TLS callback when it starts.

The reason for keeping the socket close in 2.3 and the libssh version it depends on are in `docs/decisions.md`.

### 2.5 history memory: measured against H1-H4

`bench_terminal --only=I` (Release, one fill per process, 3 processes per shape, a full default history after 300,000
pushes):

| | rc2 | rc3 | Target | Result |
|---|---|---|---|---|
| 80-column ASCII line, total | 121.2-121.9 B | 99.0-99.3 B | <= 100 (H3) | met |
| empty line, total | 41.0-41.9 B | 18.8 B | <= 20 (H3) | met |
| index overhead beyond `LineRef` | 20-22 B | | >= 4 to replace (H1) | replaced |
| index per line, ASCII | 29.5-30.1 B | 8.6-8.9 measured (8.5 accounted) | <= 8.5 (H2) | **missed by 0.1-0.4 B** |
| index per line, empty | 27.9-28.8 B | 8.3 B | <= 8.5 (H2) | met |

The H2 miss in the ASCII case is the measurement's noise floor of private bytes rather than the index (the accounted
size is exactly 8.5 bytes: 4,094 `LineRef`s per 32,752-byte block plus one spare block); it was not "fixed" further.

H4, interleaved runs of the old and the new `Scrollback` in the same build (6 runs each, medians): push B 4 KiB 242.2 ->
243.95 MB/s, B 64 KiB 243.15 -> 245.75 MB/s, C 3.38 -> 3.395 M lines/s, D 144.0 -> 147.0 MB/s, G resize reflow 65.15 ->
60.75 us, history decode 5.0 -> 4.95 M lines/s (-1 %), random view 8.85 -> 8.25 us; search full scan (3 runs)
1,182.8 -> 1,157.5 ms median, its working set 158 -> 146 MiB. All within 5 % or better: **met**. One intermediate
version without the spare chunk and spare block was 6-8 % slower in the flood (B) and was reverted.

## Part 3

### 3.1 accessibility (UI Automation)

`st_uia_walk` (a UIA client in its own process) walks every window that `st_gallery --uia` opens: the main window and
every dialog, dock and bar of the gallery (43 windows, light theme, monitor 125 %). Details in
`docs/windows/accessibility.md`.

| | rc2 | rc3 |
|---|---|---|
| Unnamed interactive controls | 56 | 0 |
| Windows whose terminal text no client can read | 8 (all with a terminal) | 0 |
| Focusable widgets UIA cannot reach | 0 real (24 first reports were matching artefacts of the check) | 0 |
| Focusable elements without a role | 0 | 0 |

Fixed: the terminal is now a read-only multi-line Edit named "Terminal" with the Text pattern
(`ui/terminal/TerminalAccessible`, `test_view::screenTextIsAccessible`); names for the Sessions dock filter, scope list
and tree, the SFTP path field, file and transfer tables, 20 profile colour swatches, the text fields inside editable
combo boxes (Profiles font, Quick Connect and session editor serial port and baud rate) and the Shortcuts key field.

What stays: no screen reader pass (Narrator, NVDA) — the check proves names, roles, focus and text exist, not that the
result is pleasant to use; the terminal exposes the screen, not the whole history at once, and no selection or colour
attributes; text-changed events carry the whole visible text; only the light theme at the monitor's scale was walked.

### 3.2 unsigned releases

README, `docs/user/getting-started.md` and SECURITY.md say that releases are not code-signed, what SmartScreen shows and
how to check a download against `SHA256SUMS.txt` (`Get-FileHash`). The optional signing switch of `tools/release.ps1`
stays for anyone who builds and signs their own copy; signing was removed from every open-item list (the earlier reports
carry a "withdrawn" note).

### 3.3 LGPL sources

`tools/release.ps1` writes `SecureTerminal-<version>-third-party-sources.zip`: the exact libssh 0.11.1 and mbedTLS 3.6.2
archives (hash-checked against the values in THIRD-PARTY-NOTICES.txt), `tools/libssh/build-libssh.bat`, the config
header changes and a README that says "Patches: none". THIRD-PARTY-NOTICES.txt names the exact Qt 6.8.3 package
(`qtbase 6.8.3-0-202503201308`, commit `c07c2d5a...`) and its official source URLs; the user guide says how to replace
the Qt and ssh DLLs. The archive is listed in `SHA256SUMS.txt`.

### 3.4 malware scan

Microsoft Defender (`MpCmdRun -Scan -ScanType 3 -DisableRemediation`, not elevated): engine 1.1.26110.6, platform
4.18.26100.4, definitions 1.465.36.0. A copy of the staged tree (29 files), the four artifacts, and the application
installed from the MSI (29 files under `%LOCALAPPDATA%\Programs\SecureTerminal`): **no threats**. Uninstalled afterwards.
The rc3 artifacts (Part 5, definitions 1.465.48.0): **no threats** (`defender-rc3.txt`).

### 3.5 publishers' hashes (one approved lookup)

* `mbedtls-3.6.2.tar.bz2`: the release page's checksum
  `8b54fb9bcf4d5a7078028e0520acddefb7900b3e66fec7f7175bb5b7d85ccdca` equals the recorded value: **match**.
* `libssh-0.11.1.tar.xz`: libssh publishes no SHA-256, only a GPG signature (`.asc`). Checking it needs the signature
  and the key downloaded, which was outside the approved lookup: **not verified** (open item).

## Part 4: publication

### 4.1 pre-publication check (whole history, 42 commits)

Searched every commit for tokens and passwords, private keys (each file with a `PRIVATE KEY` header looked at), user
names, host names, personal paths and e-mail addresses, tracked build output and files over 1 MB.

* No real key material, token or password in any commit. Files with a `PRIVATE KEY` header: code that detects or writes
  the header (`Redaction`, `KeyGen`, `HostKeyStore`) and two tests (`test_redaction`, `test_sessions_security`) with
  invented key bodies; those now say they are fakes (`b0471f5`).
* No user name, host name or personal path. The only machine-specific strings are `D:\toolchain` defaults in scripts and
  docs.
* No tracked build output. One file over 1 MB: the vendored SQLite amalgamation (`sqlite3.c`, 9.5 MB), which belongs.
* Author e-mail: rewritten to the account's no-reply address (4.2).
* Local only, never pushed: a leftover Phase 9 baseline worktree (`build-p9base-src`) still references the old commits.

### 4.2 e-mail rewrite

All 42 commits rewritten to `43869129+AhmedMaher1992@users.noreply.github.com` (author and committer) before any push;
trees, messages and dates checked identical; backup refs deleted; the repository's local `user.email` set to the
no-reply address. Cited hashes replaced in the docs and CHANGELOG (mapping below).

### 4.3-4.4 README and repository

README rewritten for strangers (what it is, a status line, three gallery screenshots checked for user, path and host
names, install and build, the unsigned note, vulnerability reporting, not affiliated with VanDyke Software or SecureCRT).
Repository https://github.com/AhmedMaher1992/secureterminal: public, default branch `main` (renamed; workflow and docs
agreed), MIT licence, description and topics; private vulnerability reporting, secret scanning and push protection
enabled; SECURITY.md points at private reporting. No other setting was changed.

### 4.5 CI

Actions pinned to commit SHAs with the tag as a comment (checkout v4.4.0, msvc-dev-cmd v1.13.0, install-qt-action v4.5.0,
cache v4.3.0, upload-artifact v4.6.2).

| Run | Commit | Result |
|---|---|---|
| 1 | `e6d3c6d` | cancelled after 3 h: `Invoke-WebRequest` to libssh.org hung |
| 2 | `be8b41a` | dependency step timed out (30 min): unpacking with Git's `tar` hung |
| 3 | `e1cdf90` | same with System32 `tar`; unpacking moved to Python `tarfile` |
| 4 | `c3636fb` | builds passed; Debug 82/84: `test_editor_launcher` (the elevated runner's folders are owned by Administrators, which the owner check refused: fixed in the product, the check now also accepts the token's default owner) and `test_conpty` (size query marker not seen: test diagnostics and wait fixed); `ci.ps1` stopped on ctest's stderr, so Release tests did not run (fixed) |
| **5** | `4fcfb07` | **green**: https://github.com/AhmedMaher1992/secureterminal/actions/runs/48813835795, 55 min 51 s |

Run 5 ran: configure, build Debug, Release, werror Debug and werror Release, all tests in Debug and Release (84/84
each; QtTest 1,526 passed, 0 failed, 1 skipped: `realVimWhenAvailable`) and the four fuzz replays. Not run: the 10
Docker suites (`test_ssh_realworld` and the `*_docker` suites), because GitHub's Windows runners cannot run the Linux
containers; README's status line says so. No test was weakened or skipped to get the green run.

## Part 5: verification

Version 1.0.0-rc3 (`8549709`). CHANGELOG, README, the user guide (first-run shell choice, unsaved edits, re-encrypting
keys, unsigned downloads, replacing DLLs) and the architecture pages updated; `test_user_docs::phase13ChangesAreDocumented`
covers the changed user-guide pages.

| Run | Command | Result |
|---|---|---|
| Debug, full suite, Docker running | `ctest --preset debug` | **94/94** in 1,209 s; QtTest 1,634 passed, 0 failed, 2 skipped, 2 XFAIL (`final-debug.txt`) |
| Release, full suite, Docker running | `tools/release.ps1` from the pushed clean commit `11a1c84` (ctest -C Release) | **94/94** (ctest 1,002 s); QtTest over 86 suites: 1,634 passed, 0 failed, 2 skipped, 2 XFAIL; the Docker suites ran (`final-release.txt`, `final-qtest-release/`) |
| werror Debug / Release | `cmake --build --preset werror` / `werror-release` | 340/340 (incremental) and 716/716 targets, 0 warnings, 0 errors |
| ASan, every suite touched in Phase 13 | `ctest --preset asan -R ...` (38 suites and the four fuzz replays; 40 entries with the fixtures) | 39 passed; `test_scrollback::lineIndexCostsAboutEightBytesPerLine` failed (20.6 B/line: ASan's redzones and quarantine inflate private bytes). The measurement is now skipped under ASan with that reason (`11a1c84`); rerun: 20 passed, **1 skipped**. QtTest 702 passed, 1 failed (before the skip), 2 skipped; no AddressSanitizer report in any log |
| UI suites on the windows platform | 40 UI suites with `ST_TEST_QPA=windows` (windows on the real desktop) | 42/42 entries; QtTest 667 passed, 0 failed, 0 skipped; nothing left running |
| Dialog checks and gallery, windows platform | `st_gallery` light/dark x 100/150/200 % | 6 runs, 0 problems each; 65 contact sheets, every one looked at: no clipped text, overlaps, unreadable colours or missing controls |
| Fuzz replays | `fuzz_parser_replay`, `fuzz_telnet_replay`, `fuzz_xmodem_replay`, `fuzz_zmodem_replay` | passed in the Debug, Release and ASan runs |
| Release artifacts | `tools/release.ps1` | stage 29 files (29,825,878 bytes), every import resolves; ZIP holds exactly the 29 staged files; MSI (WiX 5.0.2), CycloneDX SBOM and the third-party sources ZIP; `SHA256SUMS.txt` and `stage-files.sha256` LF, no BOM, 33 hashes re-checked, `sha256sum -c --strict` passes; unsigned (1,304 s in all). SHA-256: portable ZIP `e0d055a6...9b3bf913`, MSI `2485eeab...7ee0d9d3`, SBOM `70c05cbe...fa090f7a`, sources ZIP `31c41bce...8948f8a7` |
| MSI | `tools/test-msi.ps1 -PreviousMsi <rc1>,<rc2>` | **39/39** checks (`build/p13/msi/results.txt`): a 0.9.0 test version upgraded to rc3 and the downgrade refused; then the **real rc1 MSI** (Phase 12 original, `699b2a5f...7394cb`) and the **rc2 MSI rebuilt from `fb3dc92`** (`3b972961...ab53d4a3`; see "What was not done") each installed (registry value, one Apps entry, `--smoke-test` exit 0) and upgraded in place to rc3 (one Apps entry, registry value 1.0.0-rc3, installed tree equals the staged tree, `--smoke-test` exit 0); uninstall removes the folder, Start menu entry, Apps entry and registry key and keeps user data; not elevated; nothing left installed |

Skips in every full run: `test_localshell::realVimWhenAvailable` (vim.exe not installed) and
`test_localshell::pwshWhenInstalled` (PowerShell 7 not installed); in the ASan run also the memory measurement above.
Expected failures: the two lrzsz X/YMODEM EOT checks in `test_xfer_docker` (Phase 10). Test count growth since Phase 12:
93 to 94 CTest entries (`test_startup`), 1,562 to 1,634 QtTest functions and rows.

### Soak

`st_soak --minutes 180 --warmup 50 --lines-per-second 50` on the final Release build (`build-release` from
`11a1c84`, the build the artifacts came from), windows platform, Docker running: 12 panes in 3 tabs (4 local `cmd`, 4 SSH,
4 Telnet to the test container), the Phase 12 loops (one SSH and one Telnet pane ended and reconnected every 2 minutes,
a macro every 20 s, a split opened every 3 minutes and an extra tab every minute, each closed again after 20 s, an 8 MiB
SFTP upload or download every 30 s), one sample a minute, 180 minutes (3 h 0 min 18 s; `build/p13/soak/`). The window was open on the desktop and
closed itself; no process or container was left behind.

| Target (minutes 50-180) | Measured | Result |
|---|---|---|
| S1 private bytes: slope <= 4 MB/h, last-10 max - first-10 max <= 8 MB | **0.91 MB/h**, 1.70 MB (66.5-70.8 MB in the window) | met |
| S2 kernel handles: <= 30/h, <= 30 | **-0.29/h**, 0 (1,495-1,499) | met |
| S3 GDI objects: <= 10/h, <= 10 | **0/h**, 0 (26 throughout) | met |
| S4 USER objects: <= 10/h, <= 10 | **-0.01/h**, -1 (70-81) | met |
| S5 no crash, 12 panes, loops ran | 12/12 running at every sample from minute 1 on (minute 0 is taken before the panes open); 178 reconnects, 539 macros, 60 splits, 179 tabs, 0 loop problems; exit 0 | met |

**History in the soak: not every pane was full (deviation from the written setup).** The setup said every pane prints
50 lines a second, so that every default 100,000-line history is full well before minute 45. That held only for the
three local panes that print the time: the sum of all panes' history (last column) stops rising at about minute 35 and
then stays between 404,748 and 460,039 lines, which is those three panes at 300,000 lines plus the rest. The other nine
never reach the limit: the fourth local pane runs the macro and prints only its marks, and the reconnect loop ends one
SSH and one Telnet pane every 2 minutes, so each of those eight is replaced every 8 minutes, and a reconnect starts a new
terminal with an empty history (by design since Phase 9: `WorkspaceController::reconnect` replaces the runtime session).
They hold up to about 24,000 lines when they are replaced. So the plateau observed is that of three full default histories
plus eight histories that are filled and freed over and over, not twelve full ones. The total did not grow for the last
145 minutes, and memory, handles, GDI and USER objects were flat with it.

<details><summary>Per-minute table (180 samples)</summary>

| minute | private MB | handles | GDI | USER | panes running | history lines |
| --- | --- | --- | --- | --- | --- | --- |
| 0 | 50.5 | 1495 | 26 | 69 | 0/0 | 0 |
| 1 | 50.5 | 1501 | 26 | 72 | 12/12 | 52230 |
| 2 | 52.6 | 1494 | 26 | 71 | 12/12 | 98559 |
| 3 | 53.9 | 1494 | 26 | 79 | 12/12 | 131637 |
| 4 | 55.3 | 1495 | 26 | 71 | 12/12 | 178222 |
| 5 | 56.1 | 1495 | 26 | 70 | 12/12 | 199269 |
| 6 | 57.4 | 1501 | 26 | 81 | 12/12 | 245613 |
| 7 | 58.2 | 1501 | 26 | 71 | 12/12 | 218099 |
| 8 | 58.7 | 1495 | 26 | 71 | 12/12 | 262033 |
| 9 | 58.3 | 1495 | 26 | 79 | 12/12 | 209102 |
| 10 | 59.7 | 1495 | 26 | 71 | 12/12 | 250770 |
| 11 | 60.1 | 1495 | 26 | 70 | 12/12 | 244485 |
| 12 | 61.4 | 1499 | 26 | 81 | 12/12 | 286100 |
| 13 | 60.3 | 1499 | 26 | 71 | 12/12 | 279867 |
| 14 | 61.8 | 1495 | 26 | 72 | 12/12 | 321382 |
| 15 | 61.7 | 1495 | 26 | 79 | 12/12 | 291184 |
| 16 | 62.7 | 1495 | 26 | 71 | 12/12 | 332714 |
| 17 | 62.6 | 1495 | 26 | 70 | 12/12 | 302479 |
| 18 | 64.1 | 1499 | 26 | 81 | 12/12 | 338862 |
| 19 | 62.8 | 1499 | 26 | 71 | 12/12 | 326775 |
| 20 | 64.6 | 1495 | 26 | 71 | 12/12 | 362440 |
| 21 | 63.8 | 1495 | 26 | 79 | 12/12 | 350405 |
| 22 | 64.7 | 1495 | 26 | 71 | 12/12 | 385968 |
| 23 | 63.0 | 1495 | 26 | 71 | 12/12 | 349983 |
| 24 | 64.7 | 1499 | 26 | 81 | 12/12 | 385798 |
| 25 | 64.0 | 1499 | 26 | 71 | 12/12 | 349912 |
| 26 | 65.2 | 1495 | 26 | 71 | 12/12 | 385577 |
| 27 | 64.8 | 1495 | 26 | 79 | 12/12 | 373442 |
| 28 | 66.4 | 1495 | 26 | 72 | 12/12 | 409139 |
| 29 | 64.9 | 1495 | 26 | 70 | 12/12 | 396920 |
| 30 | 66.5 | 1499 | 26 | 81 | 12/12 | 432685 |
| 31 | 65.2 | 1499 | 26 | 71 | 12/12 | 396648 |
| 32 | 66.0 | 1495 | 26 | 71 | 12/12 | 432313 |
| 33 | 66.5 | 1495 | 26 | 79 | 12/12 | 396428 |
| 34 | 67.8 | 1495 | 26 | 71 | 12/12 | 432192 |
| 35 | 66.5 | 1495 | 26 | 70 | 12/12 | 416257 |
| 36 | 67.8 | 1499 | 26 | 81 | 12/12 | 446172 |
| 37 | 67.0 | 1499 | 26 | 71 | 12/12 | 428285 |
| 38 | 67.7 | 1495 | 26 | 71 | 12/12 | 458050 |
| 39 | 67.3 | 1495 | 26 | 79 | 12/12 | 416465 |
| 40 | 69.6 | 1495 | 26 | 71 | 12/12 | 446128 |
| 41 | 65.5 | 1495 | 26 | 70 | 12/12 | 404443 |
| 42 | 66.7 | 1499 | 26 | 81 | 12/12 | 434258 |
| 43 | 67.8 | 1499 | 26 | 71 | 12/12 | 416422 |
| 44 | 68.1 | 1495 | 26 | 71 | 12/12 | 446237 |
| 45 | 66.6 | 1495 | 26 | 79 | 12/12 | 428402 |
| 46 | 68.1 | 1495 | 26 | 71 | 12/12 | 458218 |
| 47 | 67.1 | 1495 | 26 | 70 | 12/12 | 416383 |
| 48 | 68.3 | 1499 | 26 | 81 | 12/12 | 446348 |
| 49 | 66.9 | 1499 | 26 | 72 | 12/12 | 404512 |
| 50 | 68.0 | 1495 | 26 | 71 | 12/12 | 434377 |
| 51 | 66.8 | 1495 | 26 | 79 | 12/12 | 416442 |
| 52 | 68.1 | 1495 | 26 | 71 | 12/12 | 446406 |
| 53 | 67.0 | 1495 | 26 | 70 | 12/12 | 428471 |
| 54 | 68.2 | 1499 | 26 | 81 | 12/12 | 458336 |
| 55 | 67.5 | 1499 | 26 | 71 | 12/12 | 416700 |
| 56 | 68.5 | 1495 | 26 | 71 | 12/12 | 446365 |
| 57 | 67.1 | 1495 | 26 | 79 | 12/12 | 404780 |
| 58 | 68.1 | 1495 | 26 | 71 | 12/12 | 434596 |
| 59 | 67.6 | 1495 | 26 | 70 | 12/12 | 416611 |
| 60 | 68.5 | 1499 | 26 | 81 | 12/12 | 446526 |
| 61 | 67.4 | 1499 | 26 | 71 | 12/12 | 428639 |
| 62 | 68.5 | 1495 | 26 | 71 | 12/12 | 458404 |
| 63 | 67.1 | 1495 | 26 | 79 | 12/12 | 416619 |
| 64 | 68.5 | 1495 | 26 | 71 | 12/12 | 446583 |
| 65 | 66.5 | 1495 | 26 | 70 | 12/12 | 404748 |
| 66 | 67.7 | 1499 | 26 | 81 | 12/12 | 434613 |
| 67 | 67.4 | 1499 | 26 | 71 | 12/12 | 416776 |
| 68 | 68.1 | 1495 | 26 | 71 | 12/12 | 446591 |
| 69 | 67.4 | 1495 | 26 | 79 | 12/12 | 428756 |
| 70 | 68.5 | 1495 | 26 | 71 | 12/12 | 458569 |
| 71 | 67.7 | 1495 | 26 | 70 | 12/12 | 416734 |
| 72 | 69.0 | 1499 | 26 | 81 | 12/12 | 446699 |
| 73 | 67.5 | 1499 | 26 | 71 | 12/12 | 404962 |
| 74 | 68.6 | 1495 | 26 | 71 | 12/12 | 434727 |
| 75 | 67.8 | 1495 | 26 | 79 | 12/12 | 416792 |
| 76 | 68.6 | 1495 | 26 | 71 | 12/12 | 446705 |
| 77 | 67.3 | 1495 | 26 | 70 | 12/12 | 428820 |
| 78 | 68.4 | 1499 | 26 | 81 | 12/12 | 458685 |
| 79 | 67.4 | 1499 | 26 | 71 | 12/12 | 416999 |
| 80 | 68.7 | 1499 | 26 | 72 | 12/12 | 446714 |
| 81 | 66.9 | 1495 | 26 | 79 | 12/12 | 404979 |
| 82 | 67.8 | 1495 | 26 | 71 | 12/12 | 434843 |
| 83 | 67.2 | 1495 | 26 | 70 | 12/12 | 417008 |
| 84 | 68.2 | 1499 | 26 | 81 | 12/12 | 446873 |
| 85 | 67.8 | 1499 | 26 | 71 | 12/12 | 428837 |
| 86 | 68.6 | 1495 | 26 | 71 | 12/12 | 458802 |
| 87 | 67.4 | 1495 | 26 | 79 | 12/12 | 417117 |
| 88 | 68.6 | 1495 | 26 | 71 | 12/12 | 446931 |
| 89 | 66.6 | 1495 | 26 | 70 | 12/12 | 405246 |
| 90 | 67.8 | 1499 | 26 | 81 | 12/12 | 435061 |
| 91 | 67.7 | 1499 | 26 | 71 | 12/12 | 417075 |
| 92 | 68.3 | 1495 | 26 | 71 | 12/12 | 446940 |
| 93 | 67.4 | 1495 | 26 | 79 | 12/12 | 429055 |
| 94 | 68.9 | 1495 | 26 | 71 | 12/12 | 458919 |
| 95 | 67.6 | 1495 | 26 | 70 | 12/12 | 417184 |
| 96 | 68.8 | 1499 | 26 | 81 | 12/12 | 446949 |
| 97 | 67.5 | 1499 | 26 | 71 | 12/12 | 405363 |
| 98 | 68.2 | 1499 | 26 | 72 | 12/12 | 435078 |
| 99 | 67.0 | 1495 | 26 | 79 | 12/12 | 417193 |
| 100 | 67.8 | 1495 | 26 | 71 | 12/12 | 447056 |
| 101 | 67.7 | 1495 | 26 | 70 | 12/12 | 429021 |
| 102 | 68.8 | 1495 | 26 | 80 | 12/12 | 458986 |
| 103 | 68.5 | 1499 | 26 | 71 | 12/12 | 417350 |
| 104 | 69.2 | 1495 | 26 | 72 | 12/12 | 447065 |
| 105 | 68.0 | 1495 | 26 | 79 | 12/12 | 405430 |
| 106 | 69.1 | 1495 | 26 | 71 | 12/12 | 435194 |
| 107 | 67.9 | 1495 | 26 | 70 | 12/12 | 417359 |
| 108 | 68.6 | 1495 | 26 | 80 | 12/12 | 447224 |
| 109 | 68.0 | 1499 | 26 | 71 | 12/12 | 429187 |
| 110 | 69.1 | 1495 | 26 | 71 | 12/12 | 459152 |
| 111 | 67.8 | 1495 | 26 | 79 | 12/12 | 417317 |
| 112 | 69.7 | 1495 | 26 | 71 | 12/12 | 447281 |
| 113 | 67.5 | 1495 | 26 | 71 | 12/12 | 405496 |
| 114 | 68.7 | 1495 | 26 | 80 | 12/12 | 435311 |
| 115 | 67.6 | 1499 | 26 | 71 | 12/12 | 417425 |
| 116 | 68.8 | 1495 | 26 | 72 | 12/12 | 447340 |
| 117 | 68.3 | 1495 | 26 | 79 | 12/12 | 429405 |
| 118 | 70.1 | 1495 | 26 | 71 | 12/12 | 459269 |
| 119 | 67.8 | 1495 | 26 | 70 | 12/12 | 417584 |
| 120 | 69.4 | 1495 | 26 | 80 | 12/12 | 447399 |
| 121 | 68.3 | 1499 | 26 | 71 | 12/12 | 405562 |
| 122 | 69.1 | 1495 | 26 | 71 | 12/12 | 435427 |
| 123 | 68.4 | 1495 | 26 | 79 | 12/12 | 417442 |
| 124 | 69.4 | 1495 | 26 | 71 | 12/12 | 447408 |
| 125 | 68.7 | 1495 | 26 | 70 | 12/12 | 429573 |
| 126 | 69.8 | 1495 | 26 | 80 | 12/12 | 459338 |
| 127 | 68.4 | 1499 | 26 | 72 | 12/12 | 417552 |
| 128 | 69.4 | 1499 | 26 | 72 | 12/12 | 447517 |
| 129 | 67.7 | 1495 | 26 | 79 | 12/12 | 405682 |
| 130 | 69.1 | 1495 | 26 | 71 | 12/12 | 435546 |
| 131 | 68.3 | 1495 | 26 | 70 | 12/12 | 417711 |
| 132 | 69.5 | 1495 | 26 | 80 | 12/12 | 447576 |
| 133 | 68.5 | 1499 | 26 | 71 | 12/12 | 429539 |
| 134 | 69.5 | 1495 | 26 | 71 | 12/12 | 459454 |
| 135 | 68.6 | 1495 | 26 | 79 | 12/12 | 417869 |
| 136 | 70.4 | 1495 | 26 | 71 | 12/12 | 447633 |
| 137 | 68.7 | 1495 | 26 | 70 | 12/12 | 405848 |
| 138 | 69.9 | 1495 | 26 | 80 | 12/12 | 435763 |
| 139 | 68.7 | 1499 | 26 | 71 | 12/12 | 417826 |
| 140 | 69.6 | 1495 | 26 | 71 | 12/12 | 447641 |
| 141 | 68.3 | 1495 | 26 | 79 | 12/12 | 429906 |
| 142 | 69.8 | 1495 | 26 | 71 | 12/12 | 459619 |
| 143 | 68.1 | 1495 | 26 | 70 | 12/12 | 417884 |
| 144 | 69.5 | 1495 | 26 | 80 | 12/12 | 447749 |
| 145 | 68.9 | 1499 | 26 | 71 | 12/12 | 406063 |
| 146 | 69.6 | 1499 | 26 | 72 | 12/12 | 435878 |
| 147 | 68.9 | 1495 | 26 | 79 | 12/12 | 417893 |
| 148 | 69.9 | 1495 | 26 | 71 | 12/12 | 447907 |
| 149 | 68.8 | 1495 | 26 | 70 | 12/12 | 429872 |
| 150 | 70.4 | 1495 | 26 | 80 | 12/12 | 459737 |
| 151 | 69.4 | 1499 | 26 | 71 | 12/12 | 417850 |
| 152 | 70.8 | 1495 | 26 | 71 | 12/12 | 447765 |
| 153 | 68.2 | 1495 | 26 | 79 | 12/12 | 406080 |
| 154 | 69.1 | 1495 | 26 | 71 | 12/12 | 435894 |
| 155 | 68.3 | 1495 | 26 | 70 | 12/12 | 418009 |
| 156 | 69.2 | 1495 | 26 | 80 | 12/12 | 447924 |
| 157 | 69.0 | 1499 | 26 | 71 | 12/12 | 429837 |
| 158 | 69.9 | 1499 | 26 | 72 | 12/12 | 459852 |
| 159 | 68.4 | 1495 | 26 | 79 | 12/12 | 418017 |
| 160 | 69.7 | 1495 | 26 | 71 | 12/12 | 447981 |
| 161 | 68.3 | 1495 | 26 | 70 | 12/12 | 406146 |
| 162 | 69.4 | 1495 | 26 | 80 | 12/12 | 436011 |
| 163 | 69.0 | 1499 | 26 | 71 | 12/12 | 418075 |
| 164 | 69.4 | 1495 | 26 | 71 | 12/12 | 448040 |
| 165 | 68.0 | 1495 | 26 | 79 | 12/12 | 429986 |
| 166 | 69.6 | 1495 | 26 | 71 | 12/12 | 459969 |
| 167 | 68.7 | 1495 | 26 | 70 | 12/12 | 418284 |
| 168 | 69.6 | 1495 | 26 | 80 | 12/12 | 448099 |
| 169 | 68.9 | 1499 | 26 | 71 | 12/12 | 406265 |
| 170 | 69.8 | 1495 | 26 | 71 | 12/12 | 436130 |
| 171 | 68.5 | 1495 | 26 | 79 | 12/12 | 418195 |
| 172 | 69.8 | 1495 | 26 | 71 | 12/12 | 448109 |
| 173 | 68.9 | 1495 | 26 | 70 | 12/12 | 430224 |
| 174 | 70.2 | 1495 | 26 | 80 | 12/12 | 460039 |
| 175 | 68.9 | 1499 | 26 | 71 | 12/12 | 418407 |
| 176 | 70.0 | 1499 | 26 | 72 | 12/12 | 448122 |
| 177 | 68.5 | 1495 | 26 | 79 | 12/12 | 406487 |
| 178 | 69.4 | 1495 | 26 | 71 | 12/12 | 436355 |
| 179 | 68.5 | 1495 | 26 | 70 | 12/12 | 418320 |
| 180 | 69.8 | 1495 | 26 | 80 | 12/12 | 448235 |

</details>

### Draft pre-release

`gh release create 1.0.0-rc3 --draft --prerelease --target 11a1c84...` with the body taken from the CHANGELOG's
1.0.0-rc3 section and five files: the portable ZIP, the MSI, the SBOM, the third-party sources ZIP and `SHA256SUMS.txt`
(checked with `sha256sum -c --strict` before the upload). GitHub's own SHA-256 of each uploaded file equals the local
value (`gh api .../releases`). The release is a **draft** (not visible to the public) marked pre-release; it was **not
published**, and no tag was created (GitHub creates the tag `1.0.0-rc3` on commit `11a1c84` only when the draft is
published).

## Measured numbers against the targets

| Target | Measured | Result |
|---|---|---|
| H1 replace the index if overhead >= 4 B/line | 20-22 B/line | replaced |
| H2 index <= 8.5 B/line | empty 8.3; ASCII 8.6-8.9 measured (8.5 accounted) | **missed by 0.1-0.4 B/line** (ASCII) |
| H3 empty <= 20 B, ASCII <= 100 B | 18.8 B, 99.0-99.3 B | met |
| H4 no slowdown beyond 5 % | every benchmark within 1 % or faster | met |
| S1-S4 soak, minutes 50-180 | 0.91 MB/h and 1.70 MB; -0.29 handles/h and 0; 0 GDI; -0.01 USER/h and -1 | met |
| S5 | 12/12 panes, every loop ran, 0 problems, exit 0 | met (3 of 12 histories full; see Soak) |

## Everything downloaded in Phase 13

* Part 3.5 (approved once): the mbedTLS 3.6.2 release page and the libssh 0.11 file listing (read, nothing kept).
* Part 4 (github.com and api.github.com approved): the `gh` calls that created and configured the repository, the
  pushes, the CI runs and their logs, the lookup of the actions' release commits.
* Part 5 (GitHub): the draft release and its uploads.
* On GitHub's runners the CI workflow downloads Qt, libssh and mbedTLS itself.

Other changes to the machine: test containers created and removed by the tests and soak (one container left by the rc2
run of the crashing browser test was removed with `docker rm -f`); MSIs installed and uninstalled for the tests and the
Defender scan (nothing left installed); a worktree `build-rc2src` to rebuild the rc2 MSI (removed at the end); private
temporary folders under `%TEMP%` created and removed by the tests (25 left by the rc2 launcher run were removed).

## What was not done

* **A screen reader pass** (Narrator, NVDA): the UIA walk checks names, roles, focus and text, not use with a reader.
* **The libssh archive's GPG signature** was not checked (3.5).
* **The resume path's 0600 narrowing** (1.1) has no test of its own.
* **Docker suites in CI**: GitHub's Windows runners cannot run the Linux containers; they run only locally.
* **The real rc2 MSI** for the upgrade test: the Part 3 run of `release.ps1` replaced `build-release`, which held the
  rc2 MSI (`6630e80f...012b36`). The rc2 MSI used for the upgrade test was rebuilt from `fb3dc92` in a separate worktree
  (`3b972961...`; not bit-identical, the MSI is not reproducible). The rc1 MSI is the original from Phase 12.
* **A soak with every pane's history full**: in this soak, three panes held a full 100,000-line history. The reconnect
  loop replaced the eight SSH and Telnet panes every 8 minutes, so their histories never filled (see Soak).
* **Manual checks**: a physical high-DPI monitor, real serial hardware, the real Windows OpenSSH agent and Pageant.

## Open items

1. Downloads that replace an existing local file give the new file the folder's inherited permissions, not those of the
   replaced file (1.1).
2. The libssh 0.11.1 archive's GPG signature (3.5).
3. Remote editing compares size and modification time in seconds: a change on the server within the same second that
   keeps the size is not noticed.
4. Generated keys use libssh's fixed container (aes128-cbc, bcrypt 16 rounds); documented with the `ssh-keygen -p -a 100`
   command. If a future libssh closes handed-over sockets itself, the extra close in `SshConnection::disconnect` must go
   (the guard test will fail first).
5. The GitHub workflow's annotations: Node 20 actions are deprecated and forced onto Node 24; newer action releases
   should be pinned when they exist.
6. rc1, rc2 and rc3 share the numeric MSI version 1.0.0 (Windows Installer has no pre-release field).
7. Earlier items: T8 over Telnet (Phase 10), lrzsz X/YMODEM EOT, the Defender false positive on a test binary (Phase 11),
   ZIP and MSI not bit-reproducible.
8. A local leftover worktree (`build-p9base-src`) keeps the pre-rewrite commits reachable on this machine only.

## Between rc3 and 1.0.0

**Yes, a few things besides hardware checks stand between rc3 and 1.0.0.** None of them is a known defect in the
product. Every rc2 review item is fixed and tested, the suites pass in Debug, Release, werror and ASan (with the skips and
expected failures listed above), CI is green, and the three-hour soak met S1-S5. What remains:

1. **A screen reader pass** (Narrator or NVDA) over the main window and the dialogs. This is a manual check, not a
   hardware check. The UIA walk proves names, roles and text exist, not that they are usable.
2. **The libssh 0.11.1 archive's GPG signature.** It was not checked (open item 2). The SHA-256 of mbedTLS was checked
   against its publisher.
3. **A test for the resume path's 0600 narrowing** (1.1). The code change has no test of its own yet.
4. **Optionally, a soak in which every pane keeps a full default history.** In this soak, three panes held full
   histories and eight were replaced by the reconnect loop every 8 minutes. Memory and handles were flat.
5. **Decisions on the open items** that are behaviour rather than defects: download permissions (1), the one-second
   resolution of the remote-changed check (3), the key container (4).
6. **The release itself**: version 1.0.0 without the pre-release label, its CHANGELOG entry, a release from a clean
   pushed commit as in this phase, and publishing it. Publishing is the owner's step.

The hardware checks still open are a physical high-DPI monitor, real serial hardware, and the real Windows OpenSSH
agent and Pageant.

## Commit hash mapping (Part 4.2)

| Old | New | Commit |
|---|---|---|
| `d3ad67c` | `38927da` | Initial commit: SecureTerminal through Phase 8a |
| `3dd2831` | `8035d0b` | Part 1: presets that work from QT_ROOT/LIBSSH_ROOT, werror preset, README rewrite |
| `7e0ee0b` | `d98d301` | Part 2: real SSH validation against Linux OpenSSH in Docker |
| `691f8ed` | `739152d` | Keep corpus snapshots byte-exact across checkouts |
| `3f68719` | `244b23a` | Part 3: Ctrl+C works in local shells started from Git Bash |
| `c4c024f` | `04336c5` | Forwarding: refuse commands the worker will never process |
| `2f2247f` | `ecbd538` | Part 4: finish Phase 8 (shortcuts, profiles, logging, UI tests, measurements) |
| `f548ef3` | `d70397e` | Part 5: verification record and Phase 8 status |
| `ca6fc18` | `d586613` | Phase 9 part 1: bounded flood latency, two-hop ProxyJump test, current limitations |
| `21678a1` | `24a037e` | Phase 9 part 2: automatic reconnect for terminals, SFTP and forwarding |
| `6428077` | `2eb26c2` | Phase 9 part 3: Windows SSH agent (OpenSSH pipe, Pageant) and agent forwarding |
| `9e14c84` | `3a9d1bc` | Phase 9 part 4: environment, startup command, logon actions, highlighting, links |
| `3eff94d` | `3f030a6` | Phase 9 part 5: SFTP drag-and-drop and resume, session export/import, hashed known_hosts |
| `da0fe95` | `79eaf1c` | Phase 9 part 6: verification, two fixes, report |
| `565ef70` | `8b64355` | Phase 10 part 1: test logs on disk, recorder fix and queue, SFTP folder resume and virtual-file drags, OSC 8 in history |
| `1409a47` | `82004ac` | Phase 10 part 2: Telnet, serial and raw TCP session types |
| `129c4fe` | `59cb838` | Phase 10 part 3: Telnet negotiation, cleartext indicator and secret warning, Telnet tests |
| `335b463` | `ae625bf` | Phase 10 part 4: serial ports, enumeration, line control, serial tests |
| `c081cc0` | `c4e6086` | Phase 10 part 5: X/Y/ZMODEM over the terminal |
| `1f7bc6c` | `7b44b4e` | Phase 10 part 6: macros, recording and the button bar |
| `a76356a` | `8ac6fbd` | Phase 10 part 7: verification, documentation and report |
| `9ee7e94` | `fff5709` | Phase 11 part 1: review fixes |
| `f8443e5` | `399df56` | Phase 11 part 2: application identity and binary hardening |
| `77ff41c` | `dd0fcff` | Phase 11 part 3: Options, About and third-party notices |
| `b3ba597` | `b573e80` | Phase 11 part 4: install tree, portable ZIP and per-user MSI |
| `4f0f3e6` | `31b4aef` | Phase 11 part 5: release script, SBOM and optional signing |
| `4bc69a0` | `43c250a` | Phase 11 part 6: CI workflow and local CI script |
| `f764be2` | `8723c8a` | Phase 11 part 7: user documentation |
| `29e800f` | `183e447` | Phase 11 part 8: architecture, decisions and README status |
| `8960ec8` | `393cec0` | Phase 11 part 8: verification report |
| `88ad135` | `27f1216` | Phase 12 part 1: rc1 review defects |
| `63efa0c` | `0a25233` | Phase 12 part 2: the application on a real display |
| `910a7df` | `0a730eb` | Phase 12 part 3: crash records and soak |
| `c55f5b2` | `e65cc8e` | Phase 12 part 4: key generation and public-key upload |
| `72129f3` | `035c4de` | Phase 12 part 5: editing remote files from the SFTP browser |
| `ecafaf3` | `0988d0c` | Phase 12 part 6: libssh and mbedTLS with CFG and CET from checked archives |
| `b4bdd1f` | `fb3dc92` | Phase 12 part 7: version 1.0.0-rc2 |
| `6bcf829` | `f0e98de` | Phase 12 part 7: verification report |
| `2e3b383` | `75e5bb7` | Phase 13 part 1: remote editing and uploads (rc2 review) |
| `468537d` | `d83bd4b` | Phase 13 part 2: other rc2 review items |
| `b7602a7` | `6787538` | Phase 13 part 3: accessibility, unsigned releases, LGPL sources, malware scan |
| `cb8f1e1` | `b0471f5` | Phase 13 part 4: mark the fake key bodies in two tests as fakes |
