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
