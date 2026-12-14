# SFTP testing

Test server: `tests/ssh/test_server.py` (asyncssh) with `--sftp-root`, `--sftp-delay-ms` and name-driven fault
injection (`denied*`, `fail_read*`, `drop_after*`, `linkhost/` with a synthetic symlink and unsafe names). No external
machine is needed.

| Suite | Scope |
|---|---|
| `test_sftp_pure` | `SftpPath`, state machine, transfer-manager scheduling, error types, local name safety. |
| `test_sftp_service` | Real SFTP against the server: auth failures, strict/changed host key, list/stat/read/write/rename/delete/mkdir/chmod, Unicode and space names, 1234-entry chunked listing, symlinks, transfers up to 100 MB with SHA-256, conflict policies, cancel latency, connection loss, idle server death, graceful/immediate close, secret/log scan. |
| `test_sftp_ui` | Models (20 000 rows, sorting), browser flows (navigate, empty/denied/missing, mkdir/rename/delete, upload/download, cancel), Sessions dock availability (SSH only), MainWindow dock and shutdown, and **terminal coexistence** (typing, output flood, resize and tab switching during a transfer). |

Metrics printed by the tests (loopback; the Python server is the main bottleneck): 100 MB upload ~22 MB/s, download
~17 MB/s, client memory +0.5 MiB, cancel latency 38–56 ms; `test_sftp_ui` prints the worst GUI event-loop gap during an
80 MB upload.

Not validated: real OpenSSH on Linux, Windows 10, interactive (visible-desktop) GUI use. `test_ssh_realworld` (Git
MSYS sshd) skips itself after a 15 s probe because that sshd never runs shell commands. There is no separate
`bench_sftp` executable; performance is measured inside the tests above.

## Phase 9

* `test_sftp_ui`: drops from Explorer (files and folders uploaded, non-local drops refused) and the lazy drag data
  (nothing transferred until the list is requested; files and folders downloaded into a private folder that is removed
  with the browser).
* `test_sftp_service`: a connection-lost download keeps exactly one partial and reports its resume information.
* `test_sftp_resume_docker` (Docker): a 96 MiB upload and a 100 MB download are interrupted by killing the server-side
  session at 25-30 %; the browser reconnects and continues from the verified offset (2026-12-07: upload interrupted at
  25,856 KiB and resumed at 29,120 KiB; download interrupted at 30,112 KiB and resumed at 33,152 KiB); sha256 equal on both
  sides, no temporaries left. A source changed during the outage and a partial whose last byte was flipped both restart
  and end with the correct content.
* Phase 14, `test_sftp_resume_docker`: modes after a resumed upload (new file and folder 0644 like an uninterrupted one,
  replaced 0750 and 0600 files keep their mode, the replacement of a 0600 file is never readable by the account
  `nobody`, a 0600 file that appears during the outage is not exposed) and a server that refuses permission changes
  (`internal-sftp -P setstat,fsetstat`). `test_sftp_service` (also in CI): access lists of local files replaced by
  downloads, the old file during repeated connection cuts, and a target that is open in another program.
