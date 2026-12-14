# SFTP security

* **Host keys:** SFTP uses `SshHandshake::verifyHostKey` and the single application `HostKeyStore` (shared via
  `WorkspaceController::hostKeyStore()`). Unknown keys prompt (or fail in strict mode); changed keys are rejected and no
  credential is sent (tested).
* **Credentials:** resolved by `SessionLauncher::prepare` through `CredentialStore`, handed to the worker through
  `QtInteraction` presets consumed once. Not stored in SQLite, the browser, or logs (sentinel scan in
  `test_sftp_service`).
* **Prompts:** password, passphrase and keyboard-interactive reuse the Phase 3 dialogs.
* **File contents** are never logged or displayed; remote files are never opened or executed; the only plaintext temp
  file is the `.stpart` being written (removed on cancel/failure). A remote `.stpart` that replaces an existing file
  is user-only (0600) until the rename (Phase 13), and so is a local `.stpart` that replaces an existing local file
  (Phase 14); the replaced file's permissions or access list are restored, or the user is told that they were not.
* **Filenames** may be sensitive. The leak scan covers passwords and file contents; diagnostic logs may contain paths.
  Unsafe Windows names from a hostile server are skipped, not written.
* **Deletion:** recursive delete needs explicit confirmation, applies only to real directories (symlinks are unlinked,
  never followed), and the remote root is protected.

## Local file names (shared with X/Y/ZMODEM downloads)

`st::sftp::isSafeLocalFileName` decides whether a name from a server may become a local file name; X/Y/ZMODEM receives
use the same rule (`xfer::safeLocalName`). A name is refused, never altered, when it is empty, `.` or `..`, contains a
path separator, `:` (drive letters, alternate data streams), `* ? " < > |` or a control character, ends with a dot or a
space (Windows strips those, so the file would get another name), or is a device name.

**Device names (Phase 11, measured).** On this machine (Windows 11 26H2, 10.0.26300, NTFS on C: and D:, identical
results; probe in `build/p11/device-probe-*.txt`), a name inside a folder never opened a device: `CON`, `con.txt`, `NUL .log`,
`CONIN$` and `COM0` each created a plain file. As a bare name (no folder), `CON`, `AUX.`, `CONIN$`,
`CONOUT$`, `COM¹`, `COM³`, `LPT¹` and `LPT³` resolve to `\.\` devices, and `CON  ` / `CONIN$ ` (trailing spaces) are
devices too, because Windows strips the spaces; `COM0`, `LPT0`, `CONERR$`, `CLOCK$`, `COM10` and `con.txt` do not.
Older Windows versions (Windows 10 and earlier Windows 11 builds) also treat a device name followed by an extension
(`CON.txt`, `NUL.tar.gz`) and a stem with trailing spaces (`CON .txt`) as the device, also inside a folder.

The rule is therefore the union, so a name is never a device on any supported Windows: the part before the first dot,
with trailing spaces removed and compared case-insensitively, must not be `CON`, `PRN`, `AUX`, `NUL`, `CONIN$`,
`CONOUT$`, `COM0`-`COM9`, `LPT0`-`LPT9`, or `COM`/`LPT` followed by a superscript `¹`, `²` or `³`. `COM0` and `LPT0`
are refused although this build creates plain files for them: Windows 10 could not be checked here. Names that are only
similar (`COM10`, `CONERR$`, `CLOCK$`, `CONSOLE.txt`, `NUL-x`) are allowed. `test_sftp_pure::windowsDeviceNamesAreRefused`
checks the list and asks Windows itself: every allowed name must not be a device as a bare name and must create exactly
one plain file of exactly that name in a folder.
