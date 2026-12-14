# Phase 14 report: 1.0.0

Phase 14 is the last fixes and the release; no new features. Commits on `main`: `832a002` (Part 1: CI), `3e6bb93` (Part 2:
last fixes), **`f04ad9b`** (Part 3: version 1.0.0, the release commit) and this report. Logs referenced below are in
`build/p14/` (not checked in).

Machine: Windows 11 (10.0.26300), MSVC 14.44, Qt 6.8.3, libssh 0.11.1 / mbedTLS 3.6.2 (`LIBSSH_ROOT` = the CFG/CET build),
Docker Desktop with the Linux test containers (`securet-keepalive`, `ST_TEST_DOCKER_OFFLINE=1`), monitor at 125 %.

"rc3" below is commit `11a1c84` with only the new tests added.

## Part 1: CI

### 1.1 test_conpty on GitHub's runner

**The product was at fault.** Both red runs (48828829282, 48914075841), and run 48802641296 of Phase 13, failed in the
same test, `test_conpty::tinyAndInvalidSizes`: it makes the console 1x1, 2x1, 10x2, 20x5 and 120x30 and then types a
command. The artifact of 48914075841 (the first with the diagnostics of Phase 13) showed the first two typed characters
echoed on the 1x1 console, then an empty prompt, and nothing for 30 s.

A small program that uses `ConPtySession` alone was run on the runner from a temporary branch (`diag-conpty-tiny`, deleted
afterwards). Cause: the console host of Windows Server 2022 (10.0.20348) throws typed input away after the console was
**one row high** and the prompt did not fit on that row. The shell shows an empty prompt and goes on working, but the typed
line is gone. `ConPtySession` passed a one-row pane straight through, and a user can make a pane that small with the
splitter. The console host of Windows 11 (10.0.26300) does not do this: 4 runs of each of 34 sequences, none lost.

| Sizes, then 120x30, input after or between the resizes | Lost, without the fix | Lost, with the fix |
|---|---|---|
| no resize; 80x24, 90x25 | 0 in every run of the program | 0 of 80 |
| the test's own sequence | 34 of 100 | not run alone |
| 1x1, 2x1 | 116 of 120, 20 of 20, 69 of 80 | 0 of 80 |
| 2x1, 3x1, 5x1, 10x1 (and one column more) | 291 of 300, 77 of 80, 303 of 320 | 0 of 320 |
| 20x1, 21x1 | 20 of 20, 38 of 80 | 0 of 80 |
| 80x1, 81x1; 120x1; a drag to one row and back (the prompt fits) | 0 of 160 | 0 of 160 |
| the same with two rows, and with three rows | 0 of 640, 0 of 640 | not run (not changed) |

Runs 49293226342, 49295135062 (the test's sequence), 49301186243, 49307413509, 49311479126 (without the fix), 49311816690
(with it); outputs in `build/p14/probe/runs/`. One control was inconclusive: with 8 busy threads on the runner every
command went unanswered within the program's short time limits, also without any resize; that says nothing about sizes.

**Fix**: the pseudoconsole gets at least two rows (`kMinConsoleRows`, `src/platform/windows/ConPtySession.h`); a one-row
pane shows one row of it. `tinyAndInvalidSizes` is **unchanged**; no test was made weaker.

| New test | Without the fix | With it |
|---|---|---|
| `test_conpty::theConsoleNeverGetsFewerThanTwoRows` (a program in the shell reports the size) | **FAIL** on every Windows: 60x1 | PASS |
| `test_conpty::inputIsNotLostAfterTheConsoleWasTiny` (16 sessions, input after and between the resizes) | passes on Windows 11 (no fault there); on the runner the program above is the evidence | PASS on both |
| `test_localshell::aOneRowPaneStaysInStepWithItsTwoRowConsole` | not run without the fix (guards the fix itself) | PASS |

**Readable failures**: `tools/ci.ps1` now calls `tools/print-test-failures.ps1`, which prints each failed test's own QtTest
output (or its console output after a crash) into the CI log; long files are shortened to the failure lines and the end.
Checked with the logs of the red run 48914075841, directly and through `ci.ps1`'s failing path.

### 1.2 workflow

* A newer push already cancelled the older run of the same branch (`concurrency`, since Phase 11; seen in runs 48825970428
  and 48826948818). Kept, with a comment.
* Pinned to the commit SHAs of releases that run on Node 24: checkout v7.0.1, cache v6.1.0, upload-artifact v7.0.2;
  install-qt-action v4.5.0 already did. **`ilammy/msvc-dev-cmd` has no newer release than v1.13.0 (Node 20)**; the runner
  forces it onto Node 24 and still prints its warning for it.

### 1.3 every run since the start of the phase

| Run | Commit | Result |
|---|---|---|
| 48828829282 | `ff3b8ad` (Phase 13) | **red**: `test_conpty` (the starting point) |
| 48914075841 | `4cb5bdc` (Phase 13) | **red**: `test_conpty` (the starting point) |
| 49293226342, 49307413509, 49311479126, 49311816690 | `diag-conpty-tiny` | completed (the diagnostic program, not the CI) |
| 49295135062, 49301186243 | `diag-conpty-tiny` | cancelled by their 30-minute limit (results up to then used above) |
| **49314584609** | `832a002` (Part 1) | **green**, 62 min |
| **49332712804** | `3e6bb93` (Part 2) | **green**, 65 min |
| **49346901092** | `f04ad9b` (release commit) | **green**, 48 min |

Three full green runs in a row, the last one on the release commit. Each ran the Debug and Release builds, both werror
builds, 84/84 tests in Debug and in Release (QtTest 1,534 passed, 0 failed, 1 skipped each: `realVimWhenAvailable`) and
the fuzz replays; the 10 Docker suites do not run there. The run of this report's own commit cannot be listed in it; see
the repository's Actions page.

## Part 2: last fixes

| Item | Test | rc3 | 1.0.0 |
|---|---|---|---|
| 2.1 a resumed upload of a new file keeps the usual mode | `test_sftp_resume_docker::resumedUploadOfANewFileKeepsTheUsualMode` | **FAIL**: 600, uninterrupted 644 | PASS |
| | `resumedFolderUploadOfNewFilesKeepsTheUsualMode` | **FAIL**: one file 600, three 644 | PASS: four 644 |
| 2.1 a resumed replacement stays private / keeps the mode | `resumedReplacementOfAPrivateFileStaysPrivate` (a loop as `nobody` tries to read every file), `resumedReplacementKeepsTheOldMode` (0750) | pass (the tests Phase 13 lacked) | PASS |
| 2.1 a 0600 file that appeared during the outage is not exposed | `aTargetThatAppearedIsNotExposedByTheResume` | passes; **fails when the narrowing is taken out** (checked) | PASS |
| 2.1 a partial that the server refuses to narrow | `aPartialThatCannotBeNarrowedIsNotContinued` | **FAIL**: continued in the readable partial | PASS: starts again in a 0600 temporary |
| 2.2 refused permission bits are reported | `refusedPermissionBitsAreReported` (OpenSSH with `-P setstat,fsetstat`) | **FAIL**: "Completed" | PASS |
| | `test_remote_edit_docker::refusedPermissionBitsAreInTheStatusMessage` | **FAIL**: "Uploaded shared.txt." | PASS |
| 2.3 downloads keep a replaced file's access rights | `test_sftp_service::downloadsKeepTheReplacedFilesAccessRights` (user-only, own list, inherited, new) | **FAIL**: the user-only file inherits from its folder | PASS |
| | `aCutDownloadLeavesTheOldFileIntactAndPrivate` (the server cuts every 256 KiB) | **FAIL**: the partial is readable like the folder | PASS |
| | `aDownloadOntoAFileInUseLeavesItAlone` | **FAIL** at its last check (the access rights); the old file was intact | PASS |
| | `replacingWorksWhileAnotherProgramReadsTheNewFile` (the second way, below) | needs the new function | PASS |

The `test_sftp_service` tests also run in CI.

* **2.1**: the partial is narrowed only when a file of the target's name exists at that moment and the partial is open to
  others. Found on the way: rc3 ignored it when the server refused the narrowing.
* **2.2**: `TransferProgress::permissionsLost`, shown in the transfer's *Status* and in the editor's status message; also
  when the old bits cannot be read.
* **2.3**: the local temporary is user-only from its creation; `ReplaceFileW` puts it in place, which keeps the old file's
  access list, attributes and encryption and leaves the old content until then. The list is compared afterwards. Where
  `ReplaceFileW` fails (measured: while another program has the new file open), the list is copied and the file renamed.
  **Not tested**: FAT/exFAT volumes and network shares (none available); if a share refuses to create a file with an
  access list, the temporary inherits the folder's rights as in rc3 (logged).
* **2.4 libssh signature (fetch approved)**: `gpg --verify` (2.4.9, from Git) reports a **good signature** on
  `libssh-0.11.1.tar.xz` (SHA-256 `14b7dcc7...9c612c1b79`, the recorded value), made 2024-08-30 by the "libssh release key",
  fingerprint **`88A2 28D8 9B07 C2C7 7D0C 7809 03D5 DF8C FDD3 E8E7`**. libssh.org names this fingerprint for releases from
  0.11.0 on. Signature, key and page came from the same site, and the key is not certified by one we already trusted.
  Recorded in `THIRD-PARTY-NOTICES.txt` and `docs/ssh/building.md`. Open item 2 of Phase 13 is closed.
* **2.5 README**: the first picture is an SSH session next to a local shell, from the new gallery entry `main-window-ssh`
  (`st_gallery`, the asyncssh test server with a fixed screen, a Command Prompt with a fixed prompt). Host, user, files and
  the prompt's path are invented.
* **2.6 old worktree**: `build-p9base-src` removed and pruned. No ref reached the old address any more, but **the reflogs of
  `HEAD` and `main` still reached 46 old commits**; with the owner's approval exactly those entries were deleted. Checked
  afterwards: no branch, remote branch, reflog or worktree reaches a commit with the old address. Two things remain:
  `.git/ORIG_HEAD`, a leftover pointer to the old commit `8965c4b` (not covered by the approval, not touched), and the
  unreachable old objects themselves until git removes them. Both are only on this machine.

The user guide said that a *cancelled* transfer can be resumed; it is removed. Corrected.

## Part 3: verification (commit `f04ad9b`)

| Run | Command | Result |
|---|---|---|
| Debug, full suite, Docker running | `ctest --preset debug` | **94/94** in 1,172 s; QtTest 1,650 passed, 0 failed, 2 skipped, 2 XFAIL |
| Release, full suite, Docker running | `tools/release.ps1` (fresh `build-release`) | **94/94**; QtTest 1,650 passed, 0 failed, 2 skipped, 2 XFAIL |
| werror Debug / Release | `cmake --build --preset werror` / `werror-release` | 0 warnings, 0 errors |
| ASan, every suite touched in this phase, and the suites around them | `ctest --preset asan -R ...` | **26/26** entries (20 suites, 4 fuzz replays, 2 fixtures); QtTest 474 passed, 0 failed, 2 skipped; no AddressSanitizer report |
| Fuzz replays | in the Debug, Release, ASan and CI runs | passed |
| UI suites, windows platform | configured with `-DST_UI_TEST_QPA=windows` | **44/44** entries (42 suites; Phase 13 ran 40); QtTest 737 passed, 0 failed, 0 skipped, 2 XFAIL; nothing left running |
| Dialog checks and gallery, windows platform | `tools/gallery.ps1` (light, dark x 100, 150, 200 %) | 6 runs, 0 problems; 66 contact sheets, every one looked at: no clipped text, overlaps or missing controls; one finding, see open item 3 |
| MSI | `tools/test-msi.ps1 -PreviousMsi <rc1>,<rc2>,<rc3>` | **49/49** checks: from a 0.9.0 test version, the real rc1 MSI (`699b2a5f...`), the rc2 MSI rebuilt in Phase 13 (`3b972961...`) and the **real rc3 MSI** (`2485eeab...`, from `build\p14\rc3-dist`) to 1.0.0; downgrade refused; uninstall leaves nothing but user data |
| Defender | `MpCmdRun -Scan -ScanType 3 -DisableRemediation`, engine 1.1.26110.6, definitions 1.465.91.0 | staged tree (29 files), artifacts (5) and installed application (29): **no threats** |

The werror, ASan, UI and gallery runs were made on `f04ad9b` before its last amendment, which only rewrapped a paragraph of
`THIRD-PARTY-NOTICES.txt` (and of the script that writes it); no code differs.

Skips in every full run: `realVimWhenAvailable` (vim.exe not installed) and `pwshWhenInstalled` (PowerShell 7 not
installed). Expected failures: the two lrzsz X/YMODEM EOT checks (Phase 10). Growth since Phase 13: 1,634 to 1,650 QtTest
functions and rows, 94 CTest entries as before.

During Part 2 Docker Desktop stopped answering once and once was found not running; the affected test runs were discarded
and repeated completely. Nothing in this table comes from them.

### Soak

`st_soak --minutes 60 --warmup 20 --lines-per-second 50` on the final Release build (`build-release` from `f04ad9b`, the
build the artifacts came from), windows platform, Docker running: the Phase 13 setup (12 panes, the same loops), 60 minutes,
targets S1-S5 of Phase 13 judged over minutes 20-60 as this phase asked. The window closed itself; no process or container
was left behind.

| Target (minutes 20-60) | Measured | Result |
|---|---|---|
| S1 private bytes: slope <= 4 MB/h, last-10 max - first-10 max <= 8 MB | **5.33 MB/h**, 1.39 MB (59.1-64.8 MB in the window) | **missed** (slope) |
| S2 kernel handles: <= 30/h, <= 30 | -5.75/h, 0 | met |
| S3 GDI objects: <= 10/h, <= 10 | 0/h, 0 (26 throughout) | met |
| S4 USER objects: <= 10/h, <= 10 | 0.19/h, -2 | met |
| S5 no crash, 12 panes connected or reconnecting at the end, loops ran | 10 running and 2 being reconnected at the last sample; 60 uploads, 59 downloads, 179 macros, 58 reconnects, 20 splits, 59 tabs, 0 loop problems | met as written; **the program's own check says "missed"** and it exited 1 (S1, S5) |

**S1.** The miss was expected and written down before the run (`build/p14/notes.md`): the window begins while histories are
still filling. At 50 lines a second the three local panes that print reach their 100,000-line limit at about minute 35.

| Minutes | Private bytes | History | rc3 (Phase 13 data), same minutes |
|---|---|---|---|
| 20-35 | +14.56 MB/h | +289,768 lines/h | +12.71 MB/h |
| 36-60 | **-0.07 MB/h** | -12,294 lines/h | +1.27 MB/h |
| 20-60 | 5.30 MB/h (from the rounded table) | +101,084 lines/h | 5.87 MB/h |

So memory stops rising when the histories stop growing, and rc3 misses the same target in the same window. There is no growth
to fix in the product, and neither the setup nor the limit was changed. 24 minutes after the plateau are a short time;
the long evidence is the three-hour soak of rc3 (0.91 MB/h over minutes 50-180). A long soak of 1.0.0 was not run.

**S5.** Every 2 minutes the soak ends one SSH and one Telnet pane and reconnects both 4 seconds later. In this run the
once-a-minute sample drifted into those 4 seconds (14 samples from minute 28 on show 10 or 11 panes, the next sample always
12), also at minute 60. Every reconnect succeeded: 2 for each of the 29 finished rounds.

<details><summary>Per-minute table</summary>

| minute | private MB | handles | GDI | USER | panes running | history lines |
| --- | --- | --- | --- | --- | --- | --- |
| 0 | 46.6 | 1489 | 26 | 69 | 0/0 | 0 |
| 1 | 47.0 | 1495 | 26 | 71 | 12/12 | 52640 |
| 2 | 48.8 | 1488 | 26 | 71 | 12/12 | 98978 |
| 3 | 49.8 | 1488 | 26 | 79 | 12/12 | 131997 |
| 4 | 51.3 | 1489 | 26 | 71 | 12/12 | 178391 |
| 5 | 52.0 | 1489 | 26 | 70 | 12/12 | 199338 |
| 6 | 53.3 | 1495 | 26 | 81 | 12/12 | 245773 |
| 7 | 54.2 | 1495 | 26 | 71 | 12/12 | 217736 |
| 8 | 54.3 | 1489 | 26 | 71 | 12/12 | 261561 |
| 9 | 55.3 | 1489 | 26 | 79 | 12/12 | 208552 |
| 10 | 55.8 | 1489 | 26 | 71 | 12/12 | 250120 |
| 11 | 54.7 | 1489 | 26 | 70 | 12/12 | 243685 |
| 12 | 56.6 | 1493 | 26 | 81 | 12/12 | 285150 |
| 13 | 57.3 | 1493 | 26 | 71 | 12/12 | 278772 |
| 14 | 58.3 | 1489 | 26 | 71 | 12/12 | 320337 |
| 15 | 57.1 | 1489 | 26 | 79 | 12/12 | 290152 |
| 16 | 58.1 | 1489 | 26 | 71 | 12/12 | 331719 |
| 17 | 57.6 | 1489 | 26 | 70 | 12/12 | 301484 |
| 18 | 58.7 | 1493 | 26 | 81 | 12/12 | 338417 |
| 19 | 58.8 | 1493 | 26 | 71 | 12/12 | 326335 |
| 20 | 59.9 | 1489 | 26 | 71 | 12/12 | 362100 |
| 21 | 59.1 | 1489 | 26 | 79 | 12/12 | 349965 |
| 22 | 60.5 | 1489 | 26 | 71 | 12/12 | 385529 |
| 23 | 59.7 | 1489 | 26 | 70 | 12/12 | 349544 |
| 24 | 61.4 | 1493 | 26 | 81 | 12/12 | 385259 |
| 25 | 60.2 | 1493 | 26 | 71 | 12/12 | 349377 |
| 26 | 61.2 | 1489 | 26 | 71 | 12/12 | 384992 |
| 27 | 60.5 | 1489 | 26 | 79 | 12/12 | 372957 |
| 28 | 61.8 | 1484 | 26 | 71 | 11/12 | 408577 |
| 29 | 61.7 | 1489 | 26 | 70 | 12/12 | 396386 |
| 30 | 63.0 | 1481 | 26 | 79 | 11/12 | 432107 |
| 31 | 62.2 | 1489 | 26 | 70 | 12/12 | 396069 |
| 32 | 62.9 | 1484 | 26 | 71 | 11/12 | 431890 |
| 33 | 62.1 | 1489 | 26 | 79 | 12/12 | 395799 |
| 34 | 63.5 | 1476 | 26 | 70 | 10/12 | 431473 |
| 35 | 62.5 | 1489 | 26 | 70 | 12/12 | 416182 |
| 36 | 64.5 | 1480 | 26 | 79 | 10/12 | 446153 |
| 37 | 63.3 | 1493 | 26 | 71 | 12/12 | 428265 |
| 38 | 64.8 | 1476 | 26 | 70 | 10/12 | 458086 |
| 39 | 62.4 | 1489 | 26 | 79 | 12/12 | 416245 |
| 40 | 63.6 | 1484 | 26 | 71 | 11/12 | 446264 |
| 41 | 62.7 | 1489 | 26 | 70 | 12/12 | 404423 |
| 42 | 63.8 | 1488 | 26 | 80 | 12/12 | 434288 |
| 43 | 62.8 | 1493 | 26 | 71 | 12/12 | 416306 |
| 44 | 63.7 | 1476 | 26 | 70 | 10/12 | 446277 |
| 45 | 63.0 | 1489 | 26 | 79 | 12/12 | 428386 |
| 46 | 64.1 | 1484 | 26 | 70 | 11/12 | 458260 |
| 47 | 63.4 | 1489 | 26 | 70 | 12/12 | 416369 |
| 48 | 64.8 | 1488 | 26 | 80 | 12/12 | 446234 |
| 49 | 62.4 | 1493 | 26 | 71 | 12/12 | 404552 |
| 50 | 63.0 | 1476 | 26 | 70 | 10/12 | 434523 |
| 51 | 63.0 | 1489 | 26 | 79 | 12/12 | 416532 |
| 52 | 64.1 | 1489 | 26 | 72 | 12/12 | 446396 |
| 53 | 63.2 | 1489 | 26 | 70 | 12/12 | 428361 |
| 54 | 63.9 | 1480 | 26 | 79 | 10/12 | 458382 |
| 55 | 63.4 | 1493 | 26 | 71 | 12/12 | 416644 |
| 56 | 64.1 | 1484 | 26 | 71 | 11/12 | 446360 |
| 57 | 62.6 | 1489 | 26 | 79 | 12/12 | 404624 |
| 58 | 63.6 | 1476 | 26 | 70 | 10/12 | 434548 |
| 59 | 63.3 | 1489 | 26 | 70 | 12/12 | 416657 |
| 60 | 64.4 | 1480 | 26 | 79 | 10/12 | 446528 |

</details>

### Release

`tools/release.ps1` from the clean, pushed commit `f04ad9b` after its green CI run (1,160 s): 29 staged files (29,837,592
bytes), every import resolves, the ZIP holds exactly the staged files, unsigned.

| File | SHA-256 |
|---|---|
| `SecureTerminal-1.0.0-win64-portable.zip` | `6b178a5d238899cc59d7e26b7ba1638a68f8ff2c4768347a6a5f7f2be9343467` |
| `SecureTerminal-1.0.0-x64.msi` | `ca53a2af85279c330138e34e424f10558356232679d20c5acc51343e90f86a3c` |
| `SecureTerminal-1.0.0.cdx.json` | `2c3e94417fabd5d1e0602f0926a918ebad2faaab5b96df7ac7ea1f3259d8426e` |
| `SecureTerminal-1.0.0-third-party-sources.zip` | `6c07fa22968fc300d88c2041a2c4d6554510ec89a005ad292639c0eabfcc48c5` |

**Draft release**: `gh release create 1.0.0 --draft --target f04ad9b...`, title "SecureTerminal 1.0.0", not a pre-release, the
CHANGELOG's 1.0.0 section as its text, five files (the four above and `SHA256SUMS.txt`). GitHub's SHA-256 of each uploaded
file equals the local value. It is a draft: **not published, and no tag exists** (GitHub creates the tag `1.0.0` on
`f04ad9b` when the owner publishes it). The rc3 draft was left as it is.

## What was not done

* **Nobody checked by hand**: a screen reader, a physical high-DPI monitor, real serial hardware, the real Windows OpenSSH
  agent and Pageant. Windows 10 itself was not tested. The README and the user guide say so (*Known limitations*).
* Docker suites in CI: the runners cannot run Linux containers.
* Local replacement on FAT/exFAT and on network shares (2.3).
* A soak of 1.0.0 that is long enough to be judged after every history is full (see Soak).
* The effect of CPU load on the runner's console host (1.1) was not followed up.

## Open items

1. `ilammy/msvc-dev-cmd` still declares Node 20 (1.2).
2. `.git/ORIG_HEAD` on the owner's machine (2.6).
3. Dark mode: the float and close icons of the docks and the small arrow of the button bar are hard to see (contrast about
   1.4:1 in the gallery's dark runs). The same in rc3, so not a regression; not changed in a phase of listed fixes.
4. Remote editing compares size and modification time in seconds: a change on the server within the same second that keeps
   the size is not noticed.
5. Generated keys use libssh's container (aes128-cbc, bcrypt 16 rounds); documented with `ssh-keygen -p -a 100`.
6. The extra socket close in `SshConnection::disconnect` must go if a future libssh closes the socket itself (a guard test
   fails first).
7. The release candidates and 1.0.0 share the numeric MSI version 1.0.0; upgrades between them work (tested).
8. From earlier phases: T8 over Telnet, lrzsz X/YMODEM EOT, the Defender false positive on a test binary (Phase 11).

## Candidates for 1.1

From the reports of Phases 11 to 13, none started:

| Candidate | Note |
|---|---|
| Grapheme clusters | width and segmentation tables from Unicode data (UAX #29), emoji ZWJ sequences; bidi later |
| Opt-in OSC 52 | write-only, per profile, size limit, visible notice; never reading; off by default |
| More macro steps | variables from prompts, conditions on output, loops with limits; kept as validated data, no script language |
| X11 forwarding | opt-in, needs a local X server and the same warning as agent forwarding |
| Release builds in CI | `tools/release.ps1` on the runner, artifacts compared with a local build |
| Reproducible archives | ZIP entry times and the MSI's package code; the files inside are already reproducible |
| Dark-mode icons | open item 3 |

## Downloads and changes to the machine

Network: GitHub (pushes, runs, logs, artifacts, the actions' releases, the draft release) and, approved once, three files
from libssh.org (the download page, the signature, the key; in `build/p14/gpg` with a throw-away key ring). Docker Desktop
was started twice. MSIs were installed and uninstalled for the tests and the scan; nothing is left installed. Temporary
worktrees and the diagnostic branch were removed.
