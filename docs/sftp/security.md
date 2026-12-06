# SFTP security

* **Host keys:** SFTP uses `SshHandshake::verifyHostKey` and the single application `HostKeyStore` (shared via
  `WorkspaceController::hostKeyStore()`). Unknown keys prompt (or fail in strict mode); changed keys are rejected and no
  credential is sent (tested).
* **Credentials:** resolved by `SessionLauncher::prepare` through `CredentialStore`, handed to the worker through
  `QtInteraction` presets consumed once. Not stored in SQLite, the browser, or logs (sentinel scan in
  `test_sftp_service`).
* **Prompts:** password, passphrase and keyboard-interactive reuse the Phase 3 dialogs.
* **File contents** are never logged or displayed; remote files are never opened or executed; the only plaintext temp
  file is the `.stpart` being written (removed on cancel/failure).
* **Filenames** may be sensitive. The leak scan covers passwords and file contents; diagnostic logs may contain paths.
  Unsafe Windows names from a hostile server are skipped, not written.
* **Deletion:** recursive delete needs explicit confirmation, applies only to real directories (symlinks are unlinked,
  never followed), and the remote root is protected.
