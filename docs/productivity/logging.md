# Terminal logging

Use **Terminal → Start Raw Terminal Logging** to record received terminal bytes. The recorder observes `TerminalSession` input before parsing, uses an 8 MiB bounded queue and a worker thread, rotates at 100 MiB, and retains up to 10 files. If the queue fills or disk I/O fails, recording stops and shows a failure indicator; terminal processing continues. Pause drops output received while paused. Stopping drains queued bytes before closing the file. Logging is manual and does not turn on automatically.

Only raw output is currently supported. It preserves ANSI and control sequences; a faithful plain-text/screen transcript is not available yet. The application logger records diagnostics, not terminal payloads. The separate developer SSH diagnostic capture is not a substitute for terminal logging.

Raw logging can capture echoed passwords, tokens, API keys, private data, command output, and server-generated secrets. Raw logs also include escape/control sequences. A prominent warning is shown before starting; filenames are generated from a sanitized session title and timestamp, and the file destination is selected explicitly. Authentication-dialog input and clipboard contents are not observed by the recorder. Protect and delete log files according to their sensitivity.
