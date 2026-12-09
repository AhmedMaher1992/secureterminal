# Threading and ownership rules

1. **GUI thread** owns all widgets, `app::Settings`, every `st::terminal::TerminalSession`, and therefore
   every `st::term::Terminal` (parser, screen, scrollback, selection). The engine is single-threaded and has no
   locks: it must only be touched from the thread that owns its session. The GUI thread never performs
   blocking network, disk, or database I/O.
2. **No thread per terminal.** I/O is event-driven: sockets/ConPTY pipes use Qt event loops
   (`QSocketNotifier`, `QWinEventNotifier`, overlapped I/O).
3. **SSH worker threads** (SSH phase): a small fixed pool of worker threads, each running a Qt event loop and
   multiplexing many non-blocking libssh2 sessions. A session lives on exactly one worker for its lifetime.
   libssh2 sessions are not thread-safe, so they are only touched from their owning worker.
4. **Cross-thread communication** is by queued signals/slots or posted events carrying value types
   (`QByteArray`, `TerminalSize`). Transports on worker threads reach the GUI thread through
   `TerminalSession::enqueue` (a queued call) and receive input through `outputReady` / `resized`.
   Shared mutable state between threads is avoided; where unavoidable it is documented at the declaration and
   protected by a mutex.
5. **Output slicing (implemented)**: `TerminalSession::enqueue` appends to a queue and schedules a queued call
   to `processQueue`, which parses in steps until an 8 ms budget is spent, emits `updated()` once, and
   re-schedules itself if data remains. Since Phase 9 the step is sized from the measured parse rate (about 2 ms of
   work, 256 B to 64 KB) and the flow-control high-water mark is the backlog parsed in about 250 ms (64 KB to 4 MB),
   so slices and the drain time stay bounded on slow builds and machines too. A flood of output therefore cannot starve input handling or painting,
   and repaints are bounded to roughly the slice rate. The queue itself is unbounded: flow control belongs to
   the transport (stop reading from the socket/pipe while `pendingBytes()` is large). The demo generator does
   exactly this. Moving parsing to a worker thread with snapshots handed to the GUI remains possible later
   because the engine has no UI dependencies, but is not needed at the measured 100+ MB/s parse speed.
6. **Storage thread** (Phase 2): one thread owns the SQLite connection; services use async request APIs.
7. **Logger** is fully thread-safe: any thread may log; one internal writer thread does file I/O.
   Logging never blocks on disk and drops (counted) when its queue is full.
8. **Ownership**: `std::unique_ptr` by default; Qt parent/child ownership for QObjects; `std::shared_ptr`
   only for genuinely shared immutable data. Transports are owned by their session object, which is
   owned by the session manager.

## Local shell (Phase 2)

Each ConPtySession owns one I/O thread (overlapped pipe I/O, process wait, drain) plus a transient closer thread for ClosePseudoConsole. Callbacks arrive on the I/O thread; LocalShellTransport stages the bytes under a mutex and hands them to the GUI thread with at most one queued drain per burst. See windows/conpty.md.

## SSH session (Phase 3)

Each SshSession owns one worker thread that is the only user of its libssh session. It waits with WSAPoll on the SSH socket plus a private loopback UDP socket used for wake-ups, never on the GUI thread. SshTransport stages output (1 MB high water) exactly like LocalShellTransport and applies the session's setOutputPaused() backpressure. Prompts are posted to the GUI thread and answered through thread-safe answer calls; a stop token releases a waiting worker on disconnect. See ssh/architecture.md.

## Session database (Phase 4)

The SQLite connection and SessionManager belong to the GUI thread and throw `Misuse` if used from another. There is no database thread: operations are short, batched and indexed (1000 sessions load in about 3 ms, see storage/performance.md), and writes cost about 2 ms (fsync). Observers run synchronously after commit; the session browser coalesces them into one reload per event-loop turn. Credential Manager calls are made on the GUI thread, one per saved secret, and only when a secret is saved, removed or a session is launched. Any future worker that needs the database must open its own connection (WAL gives concurrent readers and one writer with a 5 s busy timeout). See storage/architecture.md.


## Workspace (Phase 5)

The workspace layer is GUI-thread only: `WorkspaceController` owns the model and every `ActiveTerminal`; transports keep their own threads exactly as in Phase 2/3 and talk to the controller through queued signals (status, title, exit). Opening, closing, reconnecting and restoring never block on network or database work (the only database calls are the short Phase 4 ones: reading a saved session, saving the debounced layout). Connection attempts are limited by `LaunchPolicy` (default 4 concurrent SSH connects, FIFO queue). Shutdown is `shutdown()` (non-blocking `kill()` / `close()` on every terminal) followed by destruction, which joins workers as before. See workspace/architecture.md.


## SFTP (Phase 6)

Each SFTP browser has its own libssh session and one worker thread (`SftpService`); blocking SFTP calls never run on the GUI or terminal threads. Shutdown is bounded by shutting the socket down. See [sftp/threading.md](sftp/threading.md).

## SSH forwarding and jump hosts (Phase 7)

Each forwarding service owns one non-blocking libssh connection on its worker and multiplexes forwarding channels for
its rules. Listeners, accepted sockets and relayed data are owned by that worker. The GUI sends bounded queued commands;
it never calls blocking libssh or socket operations. Jump hops independently use the shared host-key and authentication
handshake, then a bridge thread owns their channels. See [forwarding/threading.md](forwarding/threading.md).
# Phase 8 productivity work

Search runs incrementally on the GUI event loop in bounded line batches. It reads terminal state directly through the line-source abstraction and does not create a whole-scrollback text copy. Terminal output parsing remains time-sliced in `TerminalSession`. When enabled by the user, raw output is copied into an 8 MiB bounded queue and written/rotated by a recorder worker. If that queue fills, the recorder reports failure and drains already queued data; transport reading and terminal parsing are not backpressured by log disk throughput. Broadcast input is routed synchronously by the GUI-thread-only `WorkspaceController` to each eligible `TerminalSession`; it performs no network calls or blocking I/O.

Phase 8b: plain-text transcripts are produced on the GUI thread inside the parse slice (the engine calls `lineScrolledOut` synchronously from `feed()`); the formatted text is appended to the recorder once per slice, so the recorder worker remains the only thread touching the file. Shortcut bindings (`activeShortcuts()`), the bell rate limiter and automatic log starts are GUI-thread only. Measured worst event-loop gap with 50 streaming terminals: 43.9 ms (productivity/testing.md).

## Phase 9

Reconnect schedulers (`ui/ReconnectScheduler`) are GUI-thread objects driven by `QTimer`s; an attempt is an ordinary
launch (terminal: through the connect queue; SFTP/forwarding: a new connection object with its own worker). Nothing waits
on the network on the GUI thread, and a cancelled attempt is stopped with the same non-blocking close/abort as before.

## Phase 10

* **Recorder.** One worker per recording. The queue, its byte count and the stop/pause/failed flags live in a state object
  shared by the recorder and its worker (mutex inside). `state()` and the `stateChanged`/`failed` signals change only on
  the owner (GUI) thread: the worker posts its transitions, tagged with the recording's generation so a late message of
  an earlier recording is dropped. The final Stopped-or-Failed decision is taken under the mutex, after which an overflow
  can no longer happen. Stop, restart and destruction never join a worker that still has data to write: it is detached
  and finishes the file with its own reference to the shared state.
* **Virtual-file drags.** The COM data object lives in the GUI thread's apartment and only builds descriptors and starts
  downloads there. One process-wide helper thread keeps the multithreaded apartment alive and creates the file streams;
  Explorer's reads arrive on COM's RPC threads and wait on a condition variable for the download (at most 120 minutes),
  never on the GUI thread.
* **Test runner.** Every CTest entry runs through `tests/run_test.cmake`; the child process writes straight into its log
  file, so the log survives a crash or a hang, and the wrapper stops a hung child 20 s before CTest's timeout.
* **Stream transports (Telnet, raw TCP, serial).** One worker thread per connection owns the device and the codec. It
  waits on the socket (WSAPoll plus a wake-up socket) or on the serial port's overlapped events plus a wake-up event,
  with a 200 ms ceiling per turn. Received data is staged under a mutex and delivered to the GUI thread with one queued
  call per burst; above 1 MiB staged, or while the session pauses output, the worker stops reading. Typed input, resizes
  and serial line requests are queued under the same mutex and picked up between I/O operations. close() requests a stop
  and interrupts the device; connect honours the stop token, so ending a connection attempt took 61 ms in the test.

* **File transfers (X/Y/ZMODEM).** One `TransferWorker` thread per running transfer owns the protocol engine and all disk
  I/O (`xfer/TransferFiles`); the engines themselves are single-threaded state machines without clocks or I/O. The GUI
  thread (`ui/TerminalTransfer`) feeds received bytes in, writes the worker's output to the transport when the transport
  holds less than 1 MiB unsent, and answers the worker's questions (offer, existing file) through queued calls; every
  wait on either side is bounded (100 ms). The transport stops reading when the worker is 8 MiB behind. Destroying a pane
  with a running transfer stops the worker within its bounded wait. See [protocols/xfer.md](protocols/xfer.md).
* **Macros, recording, button bar.** GUI thread only. A `MacroRunner` per pane is driven by the pane's
  `dataReceived` signal and `QTimer`s (wait timeouts, pauses); it writes through `TerminalSession::sendBytes`, so it never
  blocks. The saved secret of a credential step is read from the Credential Manager on the GUI thread when that step
  runs (one call, as for logon actions). The recorder is a plain object called from the keyboard and paste routing.
  See [sessions/macros.md](sessions/macros.md).
