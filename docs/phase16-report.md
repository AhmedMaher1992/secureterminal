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

## Part 3: one send queue (B3)

Design, rules and the security review: [send queue](terminal/send-queue.md); for users: [Sending text to a session](user/sending.md). Every way of
sending text that nobody types goes through `ui/SendQueue`, one per pane. The queue asks before every write whether it may, so no caller can
forget a rule. Schema 16 stores the delays per session; the default session holds them for new and unsaved connections.

`test_send_queue` (30 tests) runs real raw TCP panes against a peer that records every byte with its time.

| | Target | Measured (Release) |
|---|---|---|
| S1 | no delay: the same bytes as 1.1, written before the call returns | met: `test_send_queue`, and `test_workspace_ui`, `test_macro_ui`, `test_macro_runner` unchanged |
| S2 | 10 ms per character: no gap at the peer below 9 ms, mean at most 13 ms | shortest 9.78 to 10.00 ms, mean 10.6 to 10.7 ms, 120 of 120 arrived on their own |
| S3 | 100 ms per line: no gap below 99 ms, mean at most 110 ms | shortest 99.9 ms, mean 100.4 to 100.8 ms |
| S4 | a lock in the middle of a line: nothing after it, the peer has a beginning of the text | met for pane, window and all |
| S5 | 20 MB to a peer that reads 1 MB/s: at most 1 MB in the program's queues besides the text itself | 319 KB; the queue was busy for 18.6 s |
| S6 | 10 panes, 1 MB each in 8 of them: no gap of the event loop above 50 ms | 10 to 12 ms |

What the tests found on the way:

* The queue looked at a target's password prompt a second time although broadcast had just done so. A pane whose output was still being read
  got its paste 2 ms late, after the call had returned. The existing `test_workspace_ui::broadcastRoutesKeyboardAndPasteExactlyOnce` failed.
* After a password was answered the queue went on looking at the prompt, which was still on the line of the cursor, and each look counted as a
  new question: the rest of a paste waited until the next Enter. Found because a test failed under load; the test makes the moment certain now.
* The connections did not count what their worker threads held as unsent (the local shell counted nothing), so the limit for slow connections had no
  effect. And what a connection had accepted was still sent after a lock or *Cancel*. Both are corrected in the transports;
  `whatTheConnectionStillHoldsIsDiscarded` fails in all four cases without it (40 KB within 0.8 s instead of at most 8 KB).
* Two measuring errors, corrected in the instrument and not in the limits: the recording peer slept between reads, which joined neighbouring
  bytes, and `QTRY_` sleeps 10 ms between its looks on the thread whose timer is being measured (S2 looked missed with a mean of 13.4 to 14.5 ms).
* `test_dialog_checks` crashed in a fresh build tree, because it needed a file that another test had put there. The build copies it now.

A connection that is dropped within two seconds after text was sent counts as "the user left", as it did for pastes in 1.1, and is not
reconnected automatically.

## Part 4: commands (B1, B2)

Design and security review: [commands](productivity/commands.md); for users: [Commands](user/commands.md). There is still one store: a button
became a *command* with a folder and a target (schema 17), every folder can be a bar, and the Command Manager lists the folders and, in a last
group, every macro. No command is made for a macro that had no button, so nothing exists twice.

`test_commands` (25 tests), `test_migrations`, `test_macros`, and `test_lock::aLockedPaneReceivesNothing`, which now also tries commands, a queued text,
the command window to every target, and its key-by-key mode.

| | Target | Measured (Release) |
|---|---|---|
| C1 | 1,000 commands in 50 folders: 30 ms per letter in the filter | 3 to 9 ms |
| C2 | a command to 40 panes: 10 ms until every queue has it | 0.5 to 0.6 ms |
| C3 | a 1.1.0 database with 200 buttons and 200 macros: 200 ms | 31 to 32 ms |

Decided on the way:

* A command that goes beyond the active pane **always** shows its targets, also the second time. The broadcast warning of the command window, where
  the number of targets is in the button itself, comes once per run.
* An imported command for a window or for all windows becomes *Panes I choose each time*, with a note. The preview shows the full text of commands and the
  steps of macros.
* The history is for the whole program and in memory. Switched on, it is a file only the user can open, never the database. What was sent while one
  of its targets asked for a password is not in it.

## Part 5: files in and out (B4), anti-idle (B8)

Design: [text files](terminal/text-files.md), [anti-idle](terminal/anti-idle.md); for users: [Sending text to a session](user/sending.md). Files go through the send
queue, so every rule of Part 3 holds for them. Receiving takes the output behind the transfer filter and before the terminal, so neither transfers nor the
program's own messages are in the file. `test_text_files` (34 tests), and the fuzz target `fuzz_escapes` for the text with escapes.

| | Target | Measured (Release) |
|---|---|---|
| F1 | a text file of 100 MB: no gap of the event loop above 50 ms, at most 2 MB in memory | gap 5 to 11 ms, 320 KB, 6.1 s |
| F2 | 20 MB with all 256 values over raw TCP and Telnet: every byte arrives | equal SHA-256 for both |
| F3 | receiving 100 MB: complete, no gap above 50 ms | equal SHA-256, 17 to 19 ms |
| A1 | anti-idle: sent N to N + 1 seconds after the last input, never earlier | met: 1 s in the test, and 10 s through a session's setting |

Found on the way: a line end the user had chosen (CR LF) was changed back by the connection's own setting for Enter. Chosen line ends arrive exactly now;
*Enter* still follows that setting.
