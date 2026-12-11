# Editing remote files (Phase 12)

"Edit" in the SFTP browser's context menu. Code: `ui/RemoteEditor.{h,cpp}` (`RemoteEditManager`, one per browser, GUI
thread), `platform/windows/EditorLauncher.{h,cpp}`, `platform/windows/PrivateFile.{h,cpp}`; the transfers are ordinary
`SftpService` transfers.

## Flow

| Step | What happens |
|---|---|
| Name check | The remote name must pass `sftp::isSafeLocalFileName` (the rule every download uses): no device names, reserved or control characters, trailing dot or space, no separators. Anything else is refused and reported; nothing is created locally. Only regular files. |
| Private folder | First edit in a browser: `%TEMP%\SecureTerminal-edit-<64-bit random>` created with `CreateDirectoryW` and a protected DACL with one inheritable entry (the current user); every file gets a numbered subfolder, so equal names from different remote folders never meet. A lock file `in-use.lock` is held open (`FILE_FLAG_DELETE_ON_CLOSE`, no delete sharing). |
| Download | `ConflictPolicy::Fail` into the subfolder; then `stat` gives the base version (size, modification time) and the local SHA-256 is the base hash. |
| Editor | Options > *Editor for remote files* (an existing absolute `.exe`, validated) or `defaultTextEditor()`: the executable Windows associates with **.txt** (`AssocQueryStringW`), else `notepad.exe`. The edited file's own extension is never used to choose a program. Started with `CreateProcessW(application, "\"program\" \"file\"")`: no shell, no association lookup, no search path. A path containing `"` or a control character, or ending in `\`, is refused rather than quoted. |
| Saves | `QFileSystemWatcher` on the file and its folder (editors that save by renaming a new file over the old one end the file watch; the folder event re-adds it), debounced (800 ms). The file's SHA-256 is compared with the base hash: an unchanged save uploads nothing. |
| Remote check | `stat` before every upload: a different size or modification time than the base, or a deleted file, asks the user (*Overwrite the Server's Version* / *Keep the Server's Version*, default Keep). |
| Upload | `ConflictPolicy::Overwrite` upload: the data goes to `.<name>.<random>.stpart` (exclusive create) next to the file; then the temporary gets the old file's permission bits and is renamed over it. libssh uses `posix-rename@openssh.com` when the server offers it (OpenSSH does), which replaces the file atomically; only servers without it get the old file removed first (as before Phase 12). After the upload, `stat` gives the new base. |
| Lost connection | The failed upload's temporary is remembered; the browser does **not** resume edit uploads itself (`ownsTransfer`). When the browser has a connection again, the manager repeats the remote check, removes the old temporary and uploads afresh. |
| Clean-up | The folder is removed when the browser is destroyed (the lock file disappears with its handle). At application start `removeStaleFolders()` removes every `SecureTerminal-edit-*` folder whose lock file can be deleted (no running instance holds it). |

## Measured (Docker, `test_remote_edit_docker`, 7 passed; `test_editor_launcher`, 13 passed)

| Test | Result |
|---|---|
| `editUploadsEverySaveKeepingPermissions` | the script `run.sh` (750) edited twice: remote content follows every save, mode stays 750, the script runs with the new content, no `.stpart` left; an identical save uploads nothing; folder user-only (`isUserOnlyFile`), file inherits it; a live folder survives `removeStaleFolders()`; the folder is gone after the browser closes |
| `editorsThatReplaceTheFileAreFollowed` | save by write-new-then-rename is uploaded, and the next ordinary save too |
| `hostileRemoteNamesAreRefused` | `..\..\evil.txt`, `CON.txt`, `nul`, `a:b.txt`, `x*y`, a name with a tab, `trailing.`: all refused with a message, no local folder created, no editor started; a directory is refused too |
| `remoteChangeInBetweenAsks` | after a change on the server, *Keep* uploads nothing (server content unchanged), the next save asks again, *Overwrite* uploads; after our own upload the next save does not ask |
| `connectionLostDuringUploadKeepsTheRemoteFileAndRetries` | a 192 MiB upload cut by killing the SSH session: the server file keeps its old content, the browser reconnects, the upload is repeated without a question (the remote file had not changed), the server's SHA-256 equals the local one, no `.stpart` remains |
| `probeReceivesExactlyTheFile` (6 names, incl. `a & b ^ c %PATH% !x! (y); z.txt`, `-x --help.txt`, `deploy.bat`) | a probe program receives exactly one argument equal to the path; the `.bat` content is never run |

## Limits

* The comparison uses size and modification time (seconds): a change on the server within the same second that keeps the
  size is not noticed.
* Owner and group of a replaced file are those of the uploading account (SFTP cannot set them without privileges);
  permission bits are kept.
* Closing the browser deletes the local copies; changes that were not uploaded (for example while the connection is
  down) are lost. Uploads that wait for a connection are shown in the status bar.
