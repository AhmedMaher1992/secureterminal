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
