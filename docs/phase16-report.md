# Phase 16 report: 1.1.0, and the first half of 1.2

This report grows with the phase. Part 1 fixed what the review of 1.1.0-rc1 found, Part 2 is the release 1.1.0, Parts 3 to 6 are the
first half of group B of the [roadmap](roadmap.md). Logs are in `build/p16/` (not checked in).

## Part 1: findings in 1.1.0-rc1

Every row had a test that failed on the old code before anything was changed.

| # | Finding | Failing first | Fix |
|---|---|---|---|
| 1 | Questions of a connection opened over a lock and could be answered: host keys, passwords, codes, "send unencrypted?", transfers, SFTP, forwarding, remote editing, messages | `test_lock_questions`: 43 cases failed, 1 crashed | A question is not shown while a lock covers its place, an open one is closed, neither is an answer; the attempt is made again after unlocking ([locking](security/locking.md), *Questions*, with the list of every dialog) |
| 1a | found by those tests, 1.0.0 as well: closing a pane while "send unencrypted?" was open crashed | `theCleartextQuestionSurvivesTheEndOfItsPane`: access violation | logon actions and macros ask from the event loop, not inside the delivery of output |
| 2 | A lock threw away a macro recording | `test_lock::aRecordingIsReviewedAfterTheLock` | kept in memory, reviewed after unlocking |
| 3 | A hidden scratchpad lost its undo history and cursor | `test_scratchpad::aLockKeepsHistoryAndPlace` | the document is set aside as it is; the editor shows an empty one |
| 4 | README: a changed host key "is refused" | - | corrected: it asks, rejecting is the default |
| 5 | X/Y/ZMODEM moved a finished file with one attempt | `test_xfer_ui::aReceivedFileThatIsBrieflyInUseIsPutInPlace`, all three protocols | the same code as SFTP: waits up to two seconds, keeps the access rights of a replaced file |
| 5a | found by that test, 1.0.0 as well: when the move failed, the transfer still said "1 file received" | the same, "held for good" | reported as failed, with the place of the data |
| 6 | An unsaved scratchpad was lost at the end of the Windows session | `test_scratchpad::theEndOfTheSessionKeepsUnsavedText` | a user-only file, written then, offered once |
| 6a | found while writing it: after a sign-out that was called off, closing lost unsaved text without a question | the same | Windows' message about it ends that state |
| 7 | `test_session::parseStepAndHighWaterFollowTheMeasuredRate` failed on pauses of the machine | see below | the test was corrected, as approved |
| 8 | CI took 55 to 77 minutes | see *CI* | three jobs per runner |

### The corrected parser test

In 12 Debug runs the longest slice took 12.5 to 71.1 ms by the clock on the wall, but the most a thread **computed** in one slice was
10.1 to 11.9 ms every time (counted in processor cycles). The pauses of 60 to 71 ms contained 2 to 7 ms of computing. The limits are now:

| | Before | Now |
|---|---|---|
| computed in one slice | not measured | below 20 ms |
| longest slice | below 60 ms by the wall clock | no limit for a single one |
| slices above 20 ms by the wall clock | no limit | at most 5, or 2 % of them |

Three parsers slowed down on purpose fail it: a step that does not follow the measured rate (84 ms computed), 30 ms of computing in
every 400th step (34 ms; **the old limit would have let this pass**), and 15 ms of waiting in every 20th step (96 long slices).

## Part 2: version 1.1.0

Release commit `cfd0583`. Nothing of the program changed between the checks below and the files of the draft.

| Check | Result |
|---|---|
| Both werror configurations | 0 warnings |
| Full Debug suite with Docker | 106/106, QtTest 1,983 passed, 0 failed, 2 skipped (PowerShell 7 and vim are not installed here) |
| Full Release suite with Docker (inside `tools/release.ps1`) | 106/106, QtTest 1,983 passed, 0 failed, the same 2 skipped |
| UI suites on the windows platform | 51/51, QtTest 976 passed, 0 failed, 0 skipped |
| ASan: every suite touched, and the fuzz replays | 35/35, 661 passed, 0 reports |
| Gallery, both themes, 100, 150 and 200 % | 86 entries, 0 problems. The sheets were compared with those of 1.1.0-rc1 by pixel difference; only the new one was looked at by eye |
| UI Automation walk | 3,440 elements, 0 problems |
| `tools/test-msi.ps1`, with upgrades from the real 1.0.0 and 1.1.0-rc1 installers | exit 0, 42 checks |
| Defender (engine 1.1.26110.10, definitions 1.467.16.0) | no threats in the staged, packed and installed files |
| [CI run 49733566650](https://github.com/AhmedMaher1992/secureterminal/actions/runs/49733566650) | green in 33 min 41 s |

### Soak of the release build

12 panes with 50 lines a second each, 98 minutes, judged from minute 40 (the histories are full then).

| | Limit | Minutes 40 to 98, as the run judged it | Exactly 40 to 90 |
|---|---|---|---|
| S1 private bytes | 4 MB/h, 8 MB | 3.08 MB/h, 1.62 MB | 3.16 MB/h, 1.25 MB |
| S2 kernel handles | 30/h, 30 | 1.20/h, 3 | -0.41/h, 1 |
| S3 GDI objects | 10/h, 10 | 0, 0 | 0, 0 |
| S4 USER objects | 10/h, 10 | -0.82/h, -1 | 0.18/h, -1 |
| S5 loops and panes | 12 of 12, no loop problem | met | met |

The second number is the highest value of the last ten minutes minus that of the first ten. S1 is met but not by much: 3.2 MB an hour is
what to look at first in the next long run.

Two things about the run: it lasted 98 minutes instead of 90, because the soak program asked the application to quit once, at a moment when its
own snapshot loop had a third window open, and closing one of several windows does not end the application. It was ended by closing its
windows. And between minutes 15 and 38, before the judged window, the next part was compiled on the same computer at a low priority.

### Draft release

[Draft "SecureTerminal 1.1.0"](https://github.com/AhmedMaher1992/secureterminal/releases), not a pre-release, for `cfd0583`. It is not published, no tag was created, and
the older drafts are as they were. GitHub's SHA-256 of all five files is equal to the local one:

| File | Bytes | SHA-256 |
|---|---|---|
| SecureTerminal-1.1.0-win64-portable.zip | 13,480,378 | `3f23936a0751e56d453a25f7be0f2c44de7287bfafd6b78a500f5778782c66d0` |
| SecureTerminal-1.1.0-x64.msi | 10,907,648 | `ef80ac72114191158701f4e5b15a95721a083b5c895fee1b5426f975582589f5` |
| SecureTerminal-1.1.0.cdx.json | 35,557 | `1929f041d81066ae70f4d59395a27b629b48a7b99b03d83bc0b6befc89621b79` |
| SecureTerminal-1.1.0-third-party-sources.zip | 5,609,297 | `6e8269452819d26b5a504a9dbb467f2b6ccec961353197e3c0a2ab7a9b8d50b3` |
| SHA256SUMS.txt | 408 | `0f36027c53ab045a23f0fd9da3b7adccfb282523597838e5ece702253cf684f5` |
