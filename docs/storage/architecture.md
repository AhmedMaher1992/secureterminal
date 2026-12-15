# Storage architecture (Phase 4)

```
UI (SessionBrowser, SessionEditorDialog, ProfilesDialog)        no SQL, no credential API
   |
SessionManager  (src/sessions)    application operations, validation, credential lifecycle, observers
   |
Repositories    (src/sessions)    all SQL; parameterized only
   |
Database        (src/storage)     thread-confined RAII wrapper over SQLite 3.54.1 (vendored amalgamation)
```

`SessionLauncher` converts a `SavedSession` into `LocalShellConfig` / `SshSessionConfig`; it never touches SQL itself
(`prepare()` calls the manager, `toRuntime()` is pure).

## Location

`<AppLocalData>/data/sessions.db` where AppLocalData is Qt's `AppLocalDataLocation`
(`%LOCALAPPDATA%\SecureTerminal\SecureTerminal` on Windows). Never next to the executable. Development and test runs
set `SECURETERMINAL_HOME=<dir>` to get `<dir>/config`, `<dir>/data`, `<dir>/logs` (also the portable mode).
Uninstalling the program leaves the database (user data); reinstalling picks it up. Credential Manager entries
survive too and are tied to the database through opaque references (see [credentials](../security/credentials.md)).

## SQLite configuration

| Setting | Value | Why |
|---|---|---|
| `foreign_keys` | ON, verified after opening | referential integrity is part of the model |
| `journal_mode` | WAL when allowed, else DELETE | readers never block the writer; one fsync per commit |
| `synchronous` | FULL | session definitions are small and rare; durability over speed (~2 ms per save, measured). Not for what the program notes on its own: see *Durability* |
| `busy_timeout` | 5000 ms | a second connection waits instead of failing immediately |
| `trusted_schema` | OFF | defence in depth |
| `temp_store` | MEMORY, `cache_size` -4096 (4 MiB) | small, predictable |
| checkpoint | `wal_checkpoint(TRUNCATE)` on close | no stray `-wal` file after a clean exit |

WAL is enabled only if **all** hold: the database is new/empty or already carries this application's
`application_id` (a foreign database is never modified); the SQLite library version is one without the known WAL-reset
bug (3.44.6-3.44.x, 3.50.7-3.50.x or >= 3.51.3 - the bundled 3.54.1 qualifies); and the path is not a network path
(UNC / remote drive), where WAL is unsupported. Otherwise it falls back to DELETE journaling and logs why.
The `-wal` / `-shm` files are part of the database: copy or back up all three (or use `Database::backupTo`).
Recovery after a hard kill is tested (child process killed mid-transaction; committed rows survive, the
uncommitted one is gone).

## Threading

A `Database` / `SessionManager` belongs to the thread that opened it (the GUI thread); use from another thread
throws `Misuse` instead of corrupting state. Every operation is a short indexed or batched query (measured: 1000
sessions load in ~3 ms, see [performance](performance.md)), so they run synchronously; there is no database
thread. Another thread that needs the database opens its own connection (WAL: concurrent readers + one writer,
busy-timeout for the writer). Transactions are `BEGIN IMMEDIATE`, nested ones are savepoints. Observers are called
synchronously after commit.

## Failure behaviour

Open failures are classified (`NotADatabase`, `Corrupt`, `Locked`, `ReadOnly`, `Io`, `IncompatibleSchema`, ...).
The application then continues **without** saved sessions, shows the reason, and leaves the file untouched; a
database is never deleted, recreated or "repaired" automatically. See [migrations](migrations.md).

## Export boundary

`SavedSession` / `Folder` / `TerminalProfile` are plain value objects that contain no secrets and no database ids, so a
future export/import can serialize them deliberately and keep credentials out (or encrypt them separately). No export
or import exists yet and plaintext secret export is excluded by design.

## Durability (Phase 15)

A commit with `synchronous = FULL` waits until the disk has physically stored it. That is 2 to 4 ms on the development
machine, but on one of GitHub's runners (windows-2025, 1,050 commits) the median was 4.3 ms, one in twenty took more than
40 ms and the longest 634 ms. Commits run on the GUI thread, so the window stood still for that long.

| `storage::Durability` | Used for | Waits for the disk |
|---|---|---|
| `Durable` (default) | everything a person saves: sessions, folders, profiles, macros, snapshots, settings, clearing a list | yes |
| `Relaxed` | what the program notes on its own: last use of a session, recent connections, the open tabs | no |

A relaxed commit sets `synchronous = NORMAL` for its transaction (WAL only; with a rollback journal it waits as before).
After a power failure the last relaxed commits can be missing; the database is consistent. A crash or the end of the program
loses nothing, and the next durable commit also stores the relaxed ones before it. Folding the WAL back into the database
waits as well: relaxed commits leave that to durable ones and to closing until the WAL has 8,000 pages (32 MB).

The first write to a new WAL waits whatever its durability is, so `SessionManager::open` makes one that changes nothing
(`Database::startLog`), before there is a window.

Tests use a disk that takes its time (`tests/unit/slow_disk.h`, a copy of SQLite's file layer with a slower `xSync`):
`test_storage::onlyDurableCommitsWaitForTheDisk`, `test_sessions::theProgramsOwnNotesDoNotWaitForTheDisk`,
`test_startup_ui::aSlowDiskDoesNotStopTheWindow`.
