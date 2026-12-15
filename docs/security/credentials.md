# Credential storage

**Passwords and key passphrases are never stored in SQLite, in logs, in session objects or in any file of ours.**

## Why not SQLite

Anything in the database file can be copied with it (backups, support bundles, sync tools) and can only be protected
with a key the application would have to carry itself - i.e. a hard-coded key, which is obfuscation. The operating
system already has a per-user protected store whose key material is bound to the user's logon, so we use it.

## Model

* `CredentialStore` (`src/security/CredentialStore.h`) is the platform-neutral interface: `store`, `load`, `remove`,
  `listAccounts`. Secrets cross it as `SecureString`.
* `WindowsCredentialStore` (`src/platform/windows`) implements it with Windows Credential Manager generic
  credentials (`CredWriteW` & co.), target `SecureTerminal/<ref>`, `CRED_PERSIST_LOCAL_MACHINE` (DPAPI protected, this
  user only, not roamed). Limit: 2560 bytes per secret. Nothing else in the application calls Win32 credential APIs.
* `InMemoryCredentialStore` is the test double.
* SQLite holds only `sessions.credential_ref` (opaque UUID) and a `credentials(ref, kind, created_at)` row.
* The role of the secret follows the authentication method: Automatic/Password -> password, PublicKey ->
  passphrase, others -> none. Private key *files* stay where they are; only their path is saved.

## Lifecycle

| Moment | What happens |
|---|---|
| Saving a secret (editor) | DB reference committed first, then `store()`; if the store fails the reference is rolled back |
| Launching | `SessionLauncher::prepare` loads the secret into a `SecureString` inside the `LaunchPlan`, which is moved into `SshTransport::setCredentials`; the plan keeps nothing |
| After use | `SecureString` wipes its buffer on destruction / `clear()`. The plan's copies are moved into the transport (`setCredentials`); the transport's own lifetime handling follows Phase 3 (`docs/ssh/architecture.md`) |
| Changing auth method / protocol | the secret is released (removed from the store if no other session shares the reference) |
| Deleting a session or folder | references are reference-counted; the secret is removed with its last user |
| Duplicating a session | the secret is copied to a *new* reference so deleting one copy cannot break the other |
| Missing / stale secret | reported as `SecretState::Missing`, the session still opens and asks interactively; never fatal |
| Startup | `reconcileCredentials()` removes unreferenced DB records and unreferenced store entries of **this database** |

## Names in the credential store (Phase 15)

A secret is called `SecureTerminal/<id of the database>/<reference>` (schema 15, table `database_identity`). Until 1.0 the id
was missing, and at start every secret was removed that the own database did not know. An installed copy and a portable one
with a data folder of its own (`SECURETERMINAL_HOME`) therefore deleted each other's passwords. Now:

* only names with the own id are cleaned up;
* names without an id are read as before, replaced when the password is changed, and removed with their session, but an
  unknown one is left alone: it can belong to a 1.0 that is still used. Such a leftover can be deleted in Windows'
  Credential Manager;
* 1.0 does not recognise the new names as its own and leaves them alone.

Copying a database file copies its id: two copies of one database share their secrets, as before.

## Known limits

* Qt `QLineEdit` keeps typed text in a `QString`, which cannot be wiped; the editor converts to `SecureString` and
  clears the widget right after saving, but a process memory dump while the editor is open could expose it.
* A user with the same Windows logon (or malware running as them) can read Credential Manager; that is the OS
  trust boundary.
* Secrets are verified absent from the database, its `-wal`/`-shm` and backups, from every SQL statement (with bound
  values expanded) and from the log by `test_sessions_security`, which first proves its scanner can find a planted needle.
