# Editing remote files (Phase 12, revised in Phase 13)

"Edit" in the SFTP browser's context menu. Code: `ui/RemoteEditor.{h,cpp}` (`RemoteEditManager`, one per browser, GUI
thread), `platform/windows/EditorLauncher.{h,cpp}`, `platform/windows/PrivateFile.{h,cpp}`; the transfers are ordinary
`SftpService` transfers.

## Flow

| Step | What happens |
|---|---|
| Name check | The remote name must pass `sftp::isSafeLocalFileName` (the rule every download uses): no device names, reserved or control characters, trailing dot or space, no separators. Anything else is refused and reported; nothing is created locally. Only regular files. |
| Private folder | First edit in a browser: `%TEMP%\SecureTerminal-edit-<64-bit random>` created with `CreateDirectoryW` and a protected DACL with one inheritable entry (the current user); every file gets a numbered subfolder, so equal names from different remote folders never meet. A lock file `in-use.lock` is held open (`FILE_FLAG_DELETE_ON_CLOSE`, no delete sharing). |
| Download | `ConflictPolicy::Fail` into the subfolder; then `stat` gives the base version (size, modification time) and the local SHA-256 is the base hash. |
| Editor | Options > *Editor for remote files* (an existing absolute `.exe`, validated in Options and, since Phase 13, again by `launchEditor` itself, so a hand-edited `settings.ini` naming a `.cmd` or `.bat` is refused) or `defaultTextEditor()`: the executable Windows associates with **.txt** (`AssocQueryStringW`), else `notepad.exe`. The edited file's own extension is never used to choose a program. Started with `CreateProcessW(application, "\"program\" \"file\"")`: no shell, no association lookup, no search path. A path containing `"` or a control character, or ending in `\`, is refused rather than quoted. |
| Saves | `QFileSystemWatcher` on the file and its folder (editors that save by renaming a new file over the old one end the file watch; the folder event re-adds it), debounced (800 ms). The file's SHA-256 is compared with the base hash: an unchanged save uploads nothing. |
| Remote check | `stat` before every upload: a different size or modification time than the base, or a deleted file, asks the user (*Overwrite the Server's Version* / *Keep the Server's Version*, default Keep). Phase 13: the box runs a nested event loop, so the code re-checks everything after it: if the browser (and this manager) was destroyed, nothing more happens; if the file was dropped, nothing is uploaded; if the connection that made the check ended, the answer is kept for the remote version the user was asked about and the file is checked again on the new connection; the answer is applied only when the server still has that version, otherwise the user is asked again. |
| Upload | `ConflictPolicy::Overwrite` upload: the data goes to `.<name>.<random>.stpart` (exclusive create) next to the file. Since Phase 13 a temporary that replaces an existing file is created with mode **0600** (narrowed further by the server's umask) and gets the old file's permission bits only just before the rename, so the new content is never readable by an account that could not read the old file: not during the upload and not in a temporary that a cut connection leaves behind. A new file is created 0644 as before. libssh uses `posix-rename@openssh.com` when the server offers it (OpenSSH does), which replaces the file atomically; only servers without it get the old file removed first (as before Phase 12). After the upload, `stat` gives the new base. |
| Lost connection | The failed upload's temporary is remembered; the browser does **not** resume edit uploads itself (`ownsTransfer`). When the browser has a connection again, the manager repeats the remote check, removes the old temporary and uploads afresh. |
| Clean-up | Phase 13: the folder keeps a manifest `edits.json` (the browser's title, and per file the numbered subfolder, the name, the remote path and the SHA-256 of the last version that was downloaded or uploaded; nothing secret), rewritten whole and renamed into place after every change. Closing a browser's tab or the application while a copy differs from that version asks first (*Upload Now* / *Save Copies...* / *Discard Changes* / *Cancel*, not modal for the application). The folder is removed when the browser goes and nothing in it is unsaved. Otherwise (no question could be asked: shutdown, crash, kill) it stays. At start `removeStaleFolders()` removes every `SecureTerminal-edit-*` folder whose lock file can be deleted (no running instance holds it) **and** whose files all match the manifest; it never follows a junction or symbolic link (neither the candidate nor anything inside it) and skips folders the current user does not own. The kept files are offered (*Save Copies...* / *Discard* / *Decide Later*). A folder without a manifest (written by a run before 1.0.0-rc3) is offered as a whole, marked "not known whether it was uploaded". |

## Measured (Docker, `test_remote_edit_docker`, 7 passed; `test_editor_launcher`, 13 passed)

| Test | Result |
|---|---|
| `editUploadsEverySaveKeepingPermissions` | the script `run.sh` (750) edited twice: remote content follows every save, mode stays 750, the script runs with the new content, no `.stpart` left; an identical save uploads nothing; folder user-only (`isUserOnlyFile`), file inherits it; a live folder survives `removeStaleFolders()`; the folder is gone after the browser closes |
| `editorsThatReplaceTheFileAreFollowed` | save by write-new-then-rename is uploaded, and the next ordinary save too |
| `hostileRemoteNamesAreRefused` | `..\..\evil.txt`, `CON.txt`, `nul`, `a:b.txt`, `x*y`, a name with a tab, `trailing.`: all refused with a message, no local folder created, no editor started; a directory is refused too |
| `remoteChangeInBetweenAsks` | after a change on the server, *Keep* uploads nothing (server content unchanged), the next save asks again, *Overwrite* uploads; after our own upload the next save does not ask |
| `connectionLostDuringUploadKeepsTheRemoteFileAndRetries` | a 192 MiB upload cut by killing the SSH session: the server file keeps its old content, the browser reconnects, the upload is repeated without a question (the remote file had not changed), the server's SHA-256 equals the local one, no `.stpart` remains |
| `probeReceivesExactlyTheFile` (6 names, incl. `a & b ^ c %PATH% !x! (y); z.txt`, `-x --help.txt`, `deploy.bat`) | a probe program receives exactly one argument equal to the path; the `.bat` content is never run |

## Phase 13 tests (each failed on rc2 first; see docs/phase13-report.md)

| Test | Result |
|---|---|
| `uploadTemporaryIsNeverReadableByOthers` | while a 0600 file is replaced by a 64 MiB save, a root probe in the container stops the upload when the temporary appears: mode 600, the account `nobody` cannot read it (rc2: `644 READABLE`); a new file is still 644 |
| `cutConnectionLeavesNoReadableTemporary` | the probe kills the SSH session half-way: the leftover is 600 and unreadable for `nobody` (rc2: `644 READABLE`); the retried upload keeps mode 600 and leaves no temporary |
| `shutdownKeepsChangesThatWereNotUploaded` | a change that was not uploaded survives the shutdown path and the next start's clean-up (rc2: deleted) |
| `remoteChangedQuestionSurvivesTheBrowserClosing` | the browser is destroyed while the question is open: nothing is uploaded, no crash (rc2: access violation) |
| `remoteChangedQuestionSurvivesTheConnectionEnding` | the connection ends and comes back while the question is open and the file changes again: asked again, one upload (rc2: two uploads, the first over the newer server version) |
| `remoteChangedQuestionSurvivesTheFileBeingDropped` | the file is discarded while the question is open: nothing is uploaded |
| `closeAsks*`, `applicationCloseAsksFirst` | Cancel keeps the browser (and the window); Save Copies writes "name (2).txt" beside an existing file and closes; Discard deletes and closes; Upload Now asks the usual remote-changed question, uploads and then closes; with the server down the question comes again with the reason |
| `recoveredAfterAKill` | a folder without its lock (as a killed process leaves it) is kept, its file is offered with the remote path and the server label; the manifest holds no key path or key text |
| `test_editor_launcher::scriptsAndRelativeProgramsAreRefused` | a `.cmd`, `.bat`, `EDITOR.CMD`, `editor.exe.cmd` or `.com` as the editor, with every name of `probeReceivesExactlyTheFile`: refused, nothing runs (rc2: cmd.exe ran the scripts; with the name `a & b ^ c ...` it also tried to run `b`) |
| `test_editor_launcher::staleFolderCleanupNeverFollowsJunctions` | a junction named like an edit folder, and a junction inside a stale folder, both pointing at a folder with a canary file and an `in-use.lock`: the canary stays (rc2: deleted through the junction) |

## Limits

* The comparison uses size and modification time (seconds): a change on the server within the same second that keeps the
  size is not noticed.
* Owner and group of a replaced file are those of the uploading account (SFTP cannot set them without privileges);
  permission bits are kept.
* Owner and group of a replaced file are those of the uploading account, so the old file's group bits apply to that
  account's group afterwards (SFTP cannot change the owner, and the group only for a group the account belongs to).
* Phase 13 (rc2 review): closing no longer deletes changes that were not uploaded (see Clean-up above).
* Phase 14: if the server refuses to restore the old permission bits, the uploaded file stays 0600 and the status
  message says *Uploaded X, but the server refused to restore its old permissions ...*
  (`refusedPermissionBitsAreInTheStatusMessage`).
* Downloads that replace a local file keep that file's access rights since Phase 14
  ([architecture.md](architecture.md)).
