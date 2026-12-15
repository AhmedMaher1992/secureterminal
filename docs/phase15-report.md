# Phase 15 report: 1.1.0-rc1

Group A of the [roadmap](roadmap.md): windows, tabs and the session manager (A1 to A14). Logs referenced below are in
`build/p15/` (not checked in).

| Commit | Content |
|---|---|
| `73700af` | Part 1: housekeeping (second CI runner, dark-mode icons, layering, soak window) |
| `b4989fb` | Part 2: several windows, cloning, marks on tabs, themes |
| `7c35a55`, `390c3c1` | `test_conpty` on Windows Server 2025; a finished SFTP download waits for a file that is briefly in use |
| `b994276` | Part 3: snapshots, auto sessions, connect bar, notification area |
| `03f6edc`, `e3670fd` | Part 4: Active Sessions, several sessions at once, credential sets, imports; a test that read a log too early |
| `b7dd929` | Part 5: locking and scratchpad |
| `54535ae`, `1ce250f` | every database cleans up only its own secrets; version 1.1.0-rc1 |
| `c7a0c72`, `743fdd8`, `a1882f5` | found while checking Part 6: connect bar, CSV import, tests |
| `baa3ac6`, **`bd87ff3`** | found while checking Part 6: lock panel; writes that waited for the disk (the release commit) |

Machine: Windows 11 (10.0.26300), i7-12700H, MSVC 14.44, Qt 6.8.3, libssh 0.11.1 / mbedTLS 3.6.2, Docker Desktop with the
Linux test containers (`ST_TEST_DOCKER_OFFLINE=1`), monitor at 125 %.

## What was built

Every feature has a design note ([windows](workspace/windows.md), [startup](workspace/startup.md),
[session manager](sessions/session-manager.md), [locking](security/locking.md), [scratchpad](workspace/scratchpad.md)) and a
page in the [user guide](user/README.md) that `test_user_docs` checks.

| # | Feature | Tests (suite: what they prove) |
|---|---|---|
| A1 | Several windows; a tab or pane moves by dragging or menu | `test_windows_ui`: the moved tab keeps its history, selection, log and connection objects; 2.6 MB arrive complete and in order during 20 moves; a ZMODEM transfer survives 40 moves with an equal SHA-256 (`test_xfer_ui`); only our own drags are taken |
| A2 | Clone a tab or pane | `test_windows_ui::cloningOpensASecondConnection`, `aDemoPaneCannotBeCloned` |
| A3 | Snapshots | `test_startup_ui`: windows, tabs and splits come back; what is left out is counted; no secret and no terminal text is stored |
| A4 | Auto sessions | `test_startup_ui`: dead hosts hold up nobody; a folder stands for everything below it; the list is checked before it is stored |
| A5 | Connect bar, recent connections | `test_startup_ui`: names, hosts and addresses; completion; the list is limited and holds nothing but the target |
| A6 | Active Sessions | `test_manager_ui`: every pane of every window; several at once; a waiting reconnect can be cancelled |
| A7 | Default session, editing several sessions | `test_session_sets`, `test_manager_ui`: only the checked settings that apply are written, all or nothing, with preview and undo (also of a password) |
| A8 | Credential sets | `test_session_sets`: user and secret for many sessions; "always ask" stores nothing; an export holds the name only |
| A9 | Locking a session, a window, everything | `test_lock`: a locked pane receives nothing (checked at the peer); hidden output is in no picture, no accessibility tree and no search; no size change reaches the server; waits after wrong passwords; the password is in no file |
| A10 | Full screen, always on top, notification area | `test_windows_ui`, `test_startup_ui` |
| A11 | Marks on tabs, tab colour | `test_windows_ui`: new output, idle, locked; distinguishable without colour |
| A12 | Scratchpad | `test_scratchpad`: encodings and line ends are kept; nothing is lost without a question; only the path is stored |
| A13 | Theme choice | `test_windows_ui::theThemeOptionIsAppliedAndStored`, `test_theme_ui` |
| A14 | Import from CSV, PuTTY and SecureCRT's XML export | `test_textimport`, `test_manager_ui`, `fuzz_csv`: passwords are emptied before anything else sees them (planted needles), only a fixed list of registry values is read, every value passes the existing validation |

**SecureCRT's format** is not described publicly. It was read off exports that their owners publish; only their structure was
looked at, nothing of them is in the repository, and the test file is invented. The codes for parity and stop bits other than
0 are not known: such a session is imported with a note.

## Targets

Written into `build/p15/notes.md` before they were measured. Release build, this machine, unless said otherwise.

| Target | Limit | Measured | |
|---|---|---|---|
| Contrast of dock icons and the button bar's arrow, both themes | >= 3.0:1 | lowest 15.52:1 (before: 1.26:1) | met |
| W1 move a tab with 100,000 lines | 50 ms (median) | 7.7 ms | met |
| W2 flood during 20 moves; W3 ZMODEM during moves | complete, in order; same SHA-256 | yes; yes | met |
| W4 mark check, 50 panes | 1 ms | 0.06 ms | met |
| P1 four sessions next to four silent hosts | 6 s; pause of the window <= 250 ms | 3.1 s; 37 ms here, **465 ms on GitHub's windows-2025 runner** | **missed, fixed**: 27 to 29 ms in 30 runs there |
| P2 snapshot, 3 windows/20 tabs/40 panes | save 200 ms, open 200 ms | 4.5 ms, 110.8 ms | met |
| P3 connect bar, 2,000 sessions, per letter | 50 ms | 13.5 ms in Part 3; **83.0 ms** in the first full run of Part 6 | **missed, fixed**: 1.4 to 3.6 ms |
| M1 Active Sessions, 100 panes | 5 ms | 0.09 ms | met |
| M2 change and undo on 500 sessions | 1 s each | 237 ms, 356 ms | met |
| M3 CSV, 10,000 rows | 500 ms | 10.5 ms | met |
| L1 password check; longest pause meanwhile | >= 100 ms work; <= 50 ms | 402 to 759 ms; 12 to 46 ms | met |
| L2 lock and unlock 3 windows/40 panes | 100 ms | 49.9 ms, 53.5 ms | met |
| N1 scratchpad: open 5 MB; a letter at its end | 500 ms; 16 ms | 232 to 488 ms; 0.2 ms | met |

No limit was changed.

## Faults found while checking

Faults of the program. All but the last were found by the checks of Part 6, after the parts themselves had passed.

| Found by | Fault | Fix |
|---|---|---|
| reading, before a test was run | **1.0.0 as well**: at its start, SecureTerminal removed every secret in the Windows credential store that its own database did not know. An installed and a portable copy with separate data folders deleted each other's saved passwords | `54535ae`: the name of a secret contains an id of its database (schema 15); only the own ones are cleaned up |
| P3 in the full Release run | The first letter in the connect bar took up to 83 ms. The same measurement after a session had changed, which the test did not cover, showed **0.63 to 0.97 s** | `c7a0c72`: suggestions are replaced in one step; 16 to 31 ms, now with the same limit |
| `fuzz_csv` with coverage guidance, after 12,700 inputs | A row with an address without a host (`user@`) became an entry without a name. The validation refused it, so nothing was stored, but the preview did not say why | `743fdd8`; 796,229 inputs in 10 minutes since then without a finding |
| looking at the screenshots | A locked pane showed "connected" and "The connection stays open" although its connection had failed; the password field of a locked window was narrower than its own hint at 200 % | `baa3ac6` |
| P1 on GitHub's runner | **1.0.0 as well**: each database commit waits until the disk has stored it, on the GUI thread. On that runner one in twenty took more than 40 ms, the longest 634 ms, and the window stood still | `bd87ff3`: what the program notes on its own (last use, recent connections, open tabs) does not wait; what a person saves does ([Durability](storage/architecture.md)) |
| `test_sftp_resume_docker` (Part 2) | **1.0.0 as well**: a finished download failed when another program had the new file open at that moment (48 of 60 random cuts could be resumed, now 60) | `390c3c1` |

The earlier random campaign of `fuzz_csv` (873,808 inputs) had found nothing; the coverage-guided one is the useful one.

Tests that were at fault, not the program: `test_conpty` on Server 2025 (three mistakes, 40 runs there without a failure since),
`test_windows_ui` (read a log before its writer had finished; proven with a slowed writer),
`startupCommandRunsInsteadOfTheShell` (looked at the screen before the message was parsed: 2 of 15 runs under
AddressSanitizer), and the gallery's contrast check (measured buttons of docks that are behind another tab).

## 1.0.0 and 1.1

Checked with the real 1.0.0 program (`f04ad9bf23e8`, from the published ZIP) and one database:

* 1.1 opens a 1.0.0 database (schema 11) with everything in it, brings it to schema 15 and keeps a copy next to it
  (`sessions.db.bak-v11-...`).
* 1.0.0 refuses a 1.1 database: "it was created by a newer version and has not been modified"; the file's SHA-256 is the
  same afterwards. 1.0.0 starts without saved sessions and says so.
* An export of 1.1 has format 4; 1.0.0 knows up to 3 and refuses newer ones. **Read in its source, not run.**
* Secrets that 1.0 stored stay usable. 1.0 does not recognise the new names as its own and leaves them alone.

## Verification

Commit `bd87ff3` is the release. Where a run was made on an earlier commit of Part 6, the table says so and what was repeated.

| Run | Command | Result |
|---|---|---|
| Debug, full suite, Docker running | `ctest --preset debug` | **105/105** in 1,840 s; QtTest 1,907 passed, 0 failed, 2 skipped, 2 XFAIL. **Two full runs of the same commit before it were 104/105**, each time the parser test of open item 1 |
| Release, full suite, Docker running | `tools/release.ps1` (fresh `build-release`) | **105/105** in 1,018 s; QtTest 1,907 passed, 0 failed, 2 skipped, 2 XFAIL. A run before it was 103/105: the machine's network was down for 70 seconds (Windows' log names the times) while `test_conn` and `test_telnet` tested cancelling; both passed three times afterwards |
| werror Debug / Release | `cmake --build --preset werror` / `werror-release` | 0 warnings, 0 errors |
| ASan, full suite | `ctest --preset asan` on `c7a0c72` | 103/105; QtTest 1,898 passed, 2 failed, 3 skipped; **no AddressSanitizer report**. The two: the test that looked too early (fixed), and open item 6 |
| ASan, what changed after that | the 5 suites changed up to `a1882f5`, then 11 suites on `bd87ff3` | 5 of 5; 10 of 11, the eleventh is the parser test of open item 1; no AddressSanitizer report |
| Fuzz replays | in the Debug, Release, ASan and CI runs | passed |
| Fuzzers with coverage guidance, ASan | `fuzz_csv` 601 s; `fuzz_telnet`, `fuzz_xmodem`, `fuzz_zmodem` 180 s each | 796,229; 2,888,878; 418,264; 326,875 inputs, no finding |
| UI suites, windows platform | configured with `-DST_UI_TEST_QPA=windows`, on `a1882f5` | **50/50** entries (48 suites); QtTest 898 passed, 0 failed, 0 skipped; nothing left running. The six suites around the lock panel again on `baa3ac6`: passed |
| Dialog checks and gallery, windows platform | `tools/gallery.ps1` (light, dark x 100, 150, 200 %), on `baa3ac6` | 6 runs, 85 entries, 0 problems. All 85 contact sheets were looked at on `a1882f5`, which led to `baa3ac6`; the changed ones again on `baa3ac6` |
| UI Automation walk, windows platform | on `baa3ac6` | 3,427 elements, 0 problems |
| MSI | `tools/test-msi.ps1 -PreviousMsi <1.0.0>,<rc3>` | **44/44** checks: from a 0.9.0 test version, the **real 1.0.0 MSI** (`ca53a2af...`) and the real rc3 MSI (`2485eeab...`) to 1.1.0-rc1; going back to any of them is refused; uninstalling leaves nothing but user data |
| Defender | `MpCmdRun -Scan -ScanType 3 -DisableRemediation`, engine 1.1.26110.10, definitions 1.467.6.0 | staged tree (33 files), artifacts (5) and installed application (33): **no threats** |

After `baa3ac6` no file of the user interface changed; `bd87ff3` is in the session and storage layers.

Skips in every full run: `realVimWhenAvailable` (vim.exe not installed) and `pwshWhenInstalled` (PowerShell 7 not
installed); under ASan also one scrollback test. Expected failures: the two lrzsz X/YMODEM EOT checks (Phase 10). Growth since
Phase 14: 1,650 to 1,907 QtTest functions and rows, 94 to 105 CTest entries.

### CI

Both runners since Part 1: windows-2022 (VS 2022, MSVC 14.44) and windows-2025 (VS 2026, MSVC 14.52). The Docker suites
cannot run there.

| Run | Commit | 2022 | 2025 |
|---|---|---|---|
| 49396321421 | `73700af` Part 1 | green | **red**: `test_conpty` |
| 49405571037, 49452501842, 49453506986, 49455050325, 49455413799 | `diag-conpty-kill` (temporary) | diagnostic | diagnostic; the last: 40 runs, 0 failures |
| 49465893419 | `390c3c1` Part 2 | green | green |
| 49474608080 | `b994276` Part 3 | green | green |
| 49484377621 | `03f6edc` Part 4 | green | **red**: `test_windows_ui` read a log too early |
| 49501060490 | `e3670fd` | green | green |
| 49511950054 | `b7dd929` Part 5 | green | green |
| 49531406164 | `a1882f5` Part 6 | green | **red**: P1, 465 ms |
| 49551421724 | `diag-startup-gap` (temporary) | a mistake in my script | the same |
| 49553083431 | `diag-startup-gap` | 30 runs, gaps 23 to 37 ms | 30 runs, 2 over the limit (300, 318 ms), commits up to 634 ms |
| 49558850984 | `diag-startup-gap-2`, with the fix | 30 runs, 19 to 26 ms, the first one 248 ms | 30 runs, 27 to 29 ms |
| 49589951643 | `bd87ff3` (the release) | green | green |

The run of this report's own commit cannot be listed in it. The temporary branches are deleted.

### Soak

`st_soak --minutes 90 --lines-per-second 50` on the release build (`build-release` from `bd87ff3`, the build the artifacts came
from), windows platform, Docker running: 12 panes (4 local, 4 SSH, 4 Telnet) in two windows. New in this phase: a tab moves
between the windows, a pane is cloned and closed, panes and everything are locked and unlocked, a snapshot is opened and closed. The
limits are those of Phase 13, the window (minutes 40 to 90, when every history is full) was set before the run. The program
ended by itself with exit code 0; no process and no container was left behind.

| Target (minutes 40-90) | Measured | Result |
|---|---|---|
| S1 private bytes: slope <= 4 MB/h, last-10 max - first-10 max <= 8 MB | 2.46 MB/h, 2.59 MB | met |
| S2 kernel handles: <= 30/h, <= 30 | 0.63/h, 6 | met |
| S3 GDI objects: <= 10/h, <= 10 | 0/h, 0 | met |
| S4 USER objects: <= 10/h, <= 10 | 2.85/h, 2 | met |
| S5 no crash, all panes up at the end, every loop ran | 12 of 12; 90 uploads, 89 downloads, 269 macros, 88 reconnects, 30 splits, 89 tabs, 179 moves, 89 clones, 119 locks, 45 snapshots; 0 loop problems | met |

* Even and odd minutes differ by about 10 MB: every two minutes, when a sample is taken as well, the snapshot's window is open
  for 20 s. The mean is 92.5 MB over minutes 40 to 65 and 93.5 MB over minutes 65 to 90.
* The number of USER objects in the even minutes rose once by 2 at minute 72 (97/102 to 99/104) and stayed there; the cause
  was not looked for.

<details><summary>Per-minute table</summary>

| minute | private MB | handles | GDI | USER | panes running | planned reconnect | history lines |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 0 | 54.5 | 1491 | 26 | 83 | 0/0 | 0 | 0 |
| 1 | 63.2 | 1501 | 28 | 86 | 12/12 | 0 | 52777 |
| 2 | 75.0 | 1496 | 30 | 96 | 12/12 | 0 | 99168 |
| 3 | 68.3 | 1493 | 28 | 91 | 12/12 | 0 | 132010 |
| 4 | 78.4 | 1498 | 30 | 96 | 12/12 | 0 | 178178 |
| 5 | 72.0 | 1496 | 31 | 86 | 12/12 | 0 | 199212 |
| 6 | 82.0 | 1499 | 33 | 102 | 12/12 | 0 | 245422 |
| 7 | 74.3 | 1500 | 31 | 86 | 12/12 | 0 | 219413 |
| 8 | 83.3 | 1498 | 33 | 97 | 12/12 | 0 | 265657 |
| 9 | 75.9 | 1493 | 31 | 92 | 12/12 | 0 | 216928 |
| 10 | 85.1 | 1498 | 33 | 97 | 12/12 | 0 | 263106 |
| 11 | 76.0 | 1496 | 31 | 85 | 12/12 | 0 | 261840 |
| 12 | 84.6 | 1499 | 33 | 102 | 12/12 | 0 | 308175 |
| 13 | 78.2 | 1506 | 31 | 87 | 12/12 | 0 | 306733 |
| 14 | 87.8 | 1508 | 33 | 99 | 12/12 | 0 | 353118 |
| 15 | 77.7 | 1493 | 31 | 92 | 12/12 | 0 | 308305 |
| 16 | 87.9 | 1498 | 33 | 97 | 12/12 | 0 | 354618 |
| 17 | 80.5 | 1496 | 31 | 85 | 12/12 | 0 | 309795 |
| 18 | 89.3 | 1499 | 33 | 102 | 12/12 | 0 | 351430 |
| 19 | 81.6 | 1500 | 31 | 86 | 12/12 | 0 | 344325 |
| 20 | 89.4 | 1498 | 33 | 97 | 12/12 | 0 | 384859 |
| 21 | 82.6 | 1501 | 31 | 93 | 12/12 | 0 | 377563 |
| 22 | 90.8 | 1506 | 33 | 98 | 12/12 | 0 | 418194 |
| 23 | 81.3 | 1496 | 31 | 85 | 12/12 | 0 | 367580 |
| 24 | 90.5 | 1499 | 33 | 102 | 12/12 | 0 | 408081 |
| 25 | 81.3 | 1500 | 31 | 86 | 12/12 | 0 | 357560 |
| 26 | 90.9 | 1498 | 33 | 97 | 12/12 | 0 | 398004 |
| 27 | 81.9 | 1493 | 31 | 92 | 12/12 | 0 | 390848 |
| 28 | 91.6 | 1498 | 33 | 97 | 12/12 | 0 | 431385 |
| 29 | 82.7 | 1502 | 31 | 86 | 12/12 | 0 | 424137 |
| 30 | 95.5 | 1501 | 33 | 102 | 12/12 | 0 | 464722 |
| 31 | 83.7 | 1500 | 31 | 86 | 12/12 | 0 | 414110 |
| 32 | 93.5 | 1498 | 33 | 97 | 12/12 | 0 | 454504 |
| 33 | 86.8 | 1493 | 31 | 92 | 12/12 | 0 | 404032 |
| 34 | 93.1 | 1498 | 33 | 97 | 12/12 | 0 | 444572 |
| 35 | 86.0 | 1496 | 31 | 86 | 12/12 | 0 | 434346 |
| 36 | 93.3 | 1499 | 33 | 102 | 12/12 | 0 | 468989 |
| 37 | 85.3 | 1506 | 31 | 87 | 12/12 | 0 | 456034 |
| 38 | 98.5 | 1500 | 33 | 97 | 12/12 | 0 | 490869 |
| 39 | 84.0 | 1493 | 31 | 92 | 12/12 | 0 | 434406 |
| 40 | 94.7 | 1498 | 33 | 97 | 12/12 | 0 | 469046 |
| 41 | 87.0 | 1496 | 31 | 85 | 12/12 | 0 | 412873 |
| 42 | 98.3 | 1499 | 33 | 102 | 12/12 | 0 | 447420 |
| 43 | 87.3 | 1500 | 31 | 86 | 12/12 | 0 | 434465 |
| 44 | 98.7 | 1498 | 33 | 97 | 12/12 | 0 | 469200 |
| 45 | 87.9 | 1499 | 31 | 93 | 12/12 | 0 | 456153 |
| 46 | 96.8 | 1495 | 33 | 96 | 12/12 | 0 | 490933 |
| 47 | 87.7 | 1496 | 31 | 85 | 12/12 | 0 | 434520 |
| 48 | 96.6 | 1499 | 33 | 102 | 12/12 | 0 | 469262 |
| 49 | 86.3 | 1500 | 31 | 86 | 12/12 | 0 | 412893 |
| 50 | 95.4 | 1498 | 33 | 97 | 12/12 | 0 | 447828 |
| 51 | 87.1 | 1493 | 31 | 92 | 12/12 | 0 | 434580 |
| 52 | 95.7 | 1498 | 33 | 97 | 12/12 | 0 | 469412 |
| 53 | 87.7 | 1504 | 31 | 86 | 12/12 | 0 | 456265 |
| 54 | 99.7 | 1501 | 33 | 102 | 12/12 | 0 | 491154 |
| 55 | 87.6 | 1500 | 31 | 86 | 12/12 | 0 | 434833 |
| 56 | 96.2 | 1498 | 33 | 97 | 12/12 | 0 | 469336 |
| 57 | 88.1 | 1493 | 31 | 92 | 12/12 | 0 | 413013 |
| 58 | 99.8 | 1498 | 33 | 97 | 12/12 | 0 | 447658 |
| 59 | 87.1 | 1496 | 31 | 85 | 12/12 | 0 | 434752 |
| 60 | 99.6 | 1499 | 33 | 102 | 12/12 | 0 | 469441 |
| 61 | 89.4 | 1506 | 31 | 87 | 12/12 | 0 | 456394 |
| 62 | 100.5 | 1500 | 33 | 97 | 12/12 | 0 | 491179 |
| 63 | 87.8 | 1493 | 31 | 92 | 12/12 | 0 | 434765 |
| 64 | 95.9 | 1498 | 33 | 97 | 12/12 | 0 | 469459 |
| 65 | 85.8 | 1496 | 31 | 85 | 12/12 | 0 | 413137 |
| 66 | 98.9 | 1499 | 33 | 102 | 12/12 | 0 | 447779 |
| 67 | 88.8 | 1500 | 31 | 86 | 12/12 | 0 | 434826 |
| 68 | 98.7 | 1498 | 33 | 97 | 12/12 | 0 | 469661 |
| 69 | 88.9 | 1499 | 31 | 93 | 12/12 | 0 | 456513 |
| 70 | 96.2 | 1504 | 33 | 98 | 12/12 | 0 | 491349 |
| 71 | 88.7 | 1496 | 31 | 85 | 12/12 | 0 | 434977 |
| 72 | 99.5 | 1499 | 33 | 104 | 12/12 | 0 | 469593 |
| 73 | 88.8 | 1500 | 31 | 86 | 12/12 | 0 | 413170 |
| 74 | 95.4 | 1498 | 33 | 99 | 12/12 | 0 | 447823 |
| 75 | 90.1 | 1493 | 31 | 93 | 12/12 | 0 | 434957 |
| 76 | 95.7 | 1498 | 33 | 99 | 12/12 | 0 | 469411 |
| 77 | 89.2 | 1502 | 31 | 86 | 12/12 | 0 | 456646 |
| 78 | 100.7 | 1501 | 33 | 104 | 12/12 | 0 | 491285 |
| 79 | 89.7 | 1500 | 31 | 86 | 12/12 | 0 | 434924 |
| 80 | 101.3 | 1502 | 33 | 100 | 12/12 | 0 | 469718 |
| 81 | 87.2 | 1493 | 31 | 93 | 12/12 | 0 | 413295 |
| 82 | 101.1 | 1498 | 33 | 99 | 12/12 | 0 | 447896 |
| 83 | 89.8 | 1496 | 31 | 85 | 12/12 | 0 | 435081 |
| 84 | 96.6 | 1499 | 33 | 104 | 12/12 | 0 | 469482 |
| 85 | 89.5 | 1506 | 31 | 87 | 12/12 | 0 | 456770 |
| 86 | 100.5 | 1500 | 33 | 99 | 12/12 | 0 | 491405 |
| 87 | 87.3 | 1493 | 31 | 93 | 12/12 | 0 | 435141 |
| 88 | 97.2 | 1498 | 33 | 99 | 12/12 | 0 | 469831 |
| 89 | 89.7 | 1496 | 31 | 86 | 12/12 | 0 | 413318 |
| 90 | 96.3 | 1499 | 33 | 104 | 12/12 | 0 | 448016 |

</details>

### Release

`tools/release.ps1` from the clean, pushed commit `bd87ff3` after its CI run was green, in an empty build directory, 1,353 s.
The ZIP holds exactly the 33 staged files; every import resolves; icon and notices match their sources. **Not signed**, as decided.

| Artifact | Bytes | SHA-256 |
|---|---|---|
| `SecureTerminal-1.1.0-rc1-win64-portable.zip` | 13,447,390 | `840abe85d83bbf2eff905a58bd91db407f8d54096a08178bf7d77d95560812c5` |
| `SecureTerminal-1.1.0-rc1-x64.msi` | 10,883,072 | `3950b29e9c95ef3f749e3b363eb2cbb02ede27a3a7aa46f6d6e7e70a5ecb3e97` |
| `SecureTerminal-1.1.0-rc1.cdx.json` | 35,565 | `bf0220e9fd22d10c3bb5fbe455fca6805a8c73659ee8a1e5fb38014bd3b55be4` |
| `SecureTerminal-1.1.0-rc1-third-party-sources.zip` | 5,609,347 | `870072a3b3f2269cfc1caa19e134cc9d9eb2246a70cef8aa1e6c400206050ffe` |
| `SHA256SUMS.txt` | 424 | `cd62351c2df572f4fdfb965640db0b3b396b3c3584c0a457ef4f34ed19dcdf6f` |

Uploaded as a **draft** pre-release "SecureTerminal 1.1.0-rc1" for commit `bd87ff3`. The SHA-256 values GitHub computed for the
five files are the same. Nothing was published and no tag was created; publishing is up to the owner and creates the tag.

## What was not done

* **Nobody checked by hand**: a screen reader, a physical high-DPI monitor, real serial hardware, dragging tabs between
  monitors with different scales. Windows 10 was not tested.
* The import was not tried with a SecureCRT export of the owner's; see the note on its format above.
* 1.0.0 was not run against an export of 1.1 (see above).
* Docker suites in CI.
* A soak over several hours; the judged 50 minutes cannot show slow growth.

## Open items

1. **Pauses on the development machine.** `test_session::parseStepAndHighWaterFollowTheMeasuredRate` (limit 60 ms) failed in
   three full Debug runs with 68 to 70 ms. The thread computed next to nothing in those slices. A program that only
   calculates was held up for up to 62 ms as well, mostly when Windows moved it to another processor. An old and the current
   build, run in turn 30 times, calmed down at the same moment, and on GitHub's runner the slice is 10 ms. The cause on the
   machine is not known; test and limit are unchanged, so it can fail there again.
2. The first of 30 starts on a fresh windows-2022 runner had a gap of 248 ms (limit 250 ms) without a commit or a connection
   in it and with 15 ms of computing. Probably Windows loading program files; not proven.
3. Saving something by hand still waits for the disk on the GUI thread, by design; on a very slow disk that is noticeable.
4. `TransferFiles` (X/Y/ZMODEM) moves a finished file into place with a single attempt; SFTP now waits up to two seconds.
5. Text in a scratchpad that was never saved is lost when Windows ends the session.
6. `thousandSessionsLoadQuickly` took 1,017 ms once under AddressSanitizer (limit 1 s; Release 13 to 21 ms).
7. Left by 1.0: secrets whose session is gone can stay in the credential store under their old name, because they could
   belong to another copy. They can be deleted in Windows' Credential Manager.
8. From earlier phases: T8 over Telnet, lrzsz X/YMODEM EOT, `ilammy/msvc-dev-cmd` declaring Node 20, unreachable old commits
   on the owner's machine.

## For group B (1.2)

What this phase showed about the next group; nothing of it is started.

* **Every new way to send something must ask the lock** (`WorkspaceController::isLocked`): the Command window (B2), Send
  ASCII (B4), the key map (B7) and anti-idle (B8). `test_lock::aLockedPaneReceivesNothing` is the place to add them.
* **B1/B2**: "all sessions" exists as a target since the broadcast choice *All Windows*; the Active Sessions selection can
  serve as "selected sessions". The scratchpad's editor can be the base of the Command window.
* **B3**: send delays need a queue per pane that a lock, a disconnect and a closing tab can stop; the macro runner has one.
* **B9**: pausing and resuming a log exists already (Terminal menu); the rest of the item is open.
* **B12**: a TFTP server opens a port. It needs the same care as port forwarding: off by default, one bound address, a
  visible state, and the Windows firewall will ask.
* **B13**: the runner differs from this machine (compiler 14.52 against 14.44 on windows-2025), so a release made there is a
  different binary; decide on one runner first.
* Measure on the runners, not only here: two of this phase's faults showed up only there.

## Downloads and changes to the machine

Network: GitHub (pushes, runs, logs, published SecureCRT exports for their structure, the draft release) and a web search for
the latter, as the owner asked. MSIs were installed and uninstalled for the tests and
the scan; nothing is left installed. Temporary branches and the temporary worktree were removed.
