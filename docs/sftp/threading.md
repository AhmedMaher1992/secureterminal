# SFTP threading, transfers and shutdown

## Threads

* GUI thread: `SftpController`, `SftpConnection`, models, `SftpBrowser`. Never calls libssh.
* One `SftpService` worker per SFTP connection; the only thread touching that libssh session. Terminal SSH sessions
  are separate libssh sessions on separate threads.
* Worker → GUI via queued signals. Models update on the GUI thread only; listings arrive in chunks of 500 entries.

## Worker loop

Each iteration: drain GUI commands → run at most one request (list/stat/mkdir/rename/delete/chmod) → move **one 32 KiB
chunk** per active transfer, round-robin. Browsing stays responsive during transfers.

## Transfers

* `SftpTransferManager`: max 2 active (configurable), FIFO queue bounded at 1000, finished history bounded at 200.
* Streaming with one 32 KiB buffer per transfer; memory does not grow with file size (100 MB up+down: client working
  set +0.5 MiB in test).
* Data is written to a temporary name (`.name.<hex>.stpart`, remote or local) and renamed into place on success.
* Progress is throttled to one update per 100 ms per transfer.
* Conflict policy: Overwrite / Skip / Rename (numbered) / Fail, with one batch answer per request. Remote `rename`
  does not overwrite, so Overwrite removes the destination first.

### Cancellation and partial files

Cancel stops issuing reads/writes, closes the handle, **deletes the temporary partial file** and reports `Cancelled`.
The destination is never left half-written. If the connection is already dead, the remote temp file cannot be removed
and is reported as `keptPartial` with its path. Measured cancel latency: 38–56 ms.

## Shutdown (bounded)

* `SftpService::close()`: graceful (cancel transfers, clean up, disconnect); the GUI falls back to `abort()` after 3 s.
* `requestDisconnect()`: immediate `shutdown(SD_BOTH)` on the socket (fd guarded by a mutex) so blocking libssh calls
  return; the worker exits and is joined.
* `MainWindow::closeEvent` calls `SftpController::shutdown()` (immediate).
* Idle disconnect detection uses `WSAPoll` + `recv(MSG_PEEK)` (libssh's packet pump is not public).
* A lost connection fails active transfers with `ConnectionLost`; the browser shows a disconnected state with a manual
  Reconnect button.
