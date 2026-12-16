# One queue for everything that is sent for you (1.2)

Design note, written before the code (Phase 16 part 3): roadmap item B3, and the base for commands, the command window, files
and key maps.

## Why

Until 1.1 paste, buttons and macros each wrote straight into the connection, and each had to know the rules itself: is the pane
locked, does a file transfer own it, is it at a password prompt. A device that reads slowly (a serial console, a switch that takes a
configuration line by line) loses characters when everything arrives at once. Both need the same thing: **one queue per pane**
that everything generated passes through.

```
paste, button, macro, command, text file        the user's keys
              |                                     |
              v                                     v
        SendQueue::send()                   SendQueue::typed()        one queue per pane, owned by ActiveTerminal
              |  pacing, rules, progress            |
              +----------------+--------------------+
                               v
                    TerminalSession::sendBytes()
```

## Pacing

| Setting | Values | Meaning |
|---|---|---|
| Delay per character | 0 to 1,000 ms | a pause after every character (a whole UTF-8 character, never half of one) |
| Delay per line | 0 to 60,000 ms | a pause after every line end |
| Wait for a prompt | text or regular expression, 0.1 to 600 s | the next line is sent when the text has appeared in the output that came after the line before |

Set per saved session and in the default session; the default is no delay. Panes without a saved session (Quick Connect, local
shells) use the default session's values.

**Without a delay everything is as it was**: what fits is written at once, in the same call and the same bytes. Only a text of more
than 64 KB is handed over piece by piece, as fast as the connection takes it.

With any delay, a paste is sent **without the bracketed-paste marks**. The marks tell the program to treat everything up to the end
mark as one block. Waiting between its lines would be pointless, and a paste that stops half way would leave the program in
paste mode. The question about several lines is asked as always.

## Rules (in the queue, not in its callers)

| Event | What the queue does |
|---|---|
| The pane is locked, by any lock | stops; what is left is thrown away |
| The connection ends, the pane closes, the pane connects again | the same. Nothing is kept for the next connection |
| A file transfer starts | the same |
| The user presses Cancel, or types Ctrl+C | the same; the Ctrl+C itself is sent at once |
| A prompt does not come in time | the same |
| The pane asks for a password or a code | waits. Continues when the user has answered (Enter) or given up (Ctrl+C, Ctrl+D) |
| The connection is slow | waits while more than 256 KB are unsent |

* The rules are asked before **every** write, also between two characters of a line.
* **The password prompt**: the rule is the one broadcast has, with the same per-pane state. What the user sends right now
  into a pane may be the answer, so the first line of it goes out (as typing does). Everything that waited, every further line
  and everything for another pane than the one in front waits instead.
* **Typing** while something is being sent: at a line boundary it goes out at once. In the middle of a line it waits for the end of
  that line, so it never lands inside it. Ctrl+C does not wait.
* **What was thrown away is said**: a line in the terminal and the bar name the reason and how much was sent
  ("12 of 40 lines"). Never what it was.

## What the user sees

A bar above the terminal while something is being sent for longer than a moment: what (paste, button, macro, file, command), the
line it is at, what it waits for, and **Cancel**. The same bar shows why it stopped.

## Memory

A text is held once. A file is read ahead by at most 256 KB on a thread of its own. A connection gets the next 64 KB only when less
than 256 KB of it are unsent. At most 100 entries wait per pane; more are refused with a message.

Every transport counts as unsent what its worker thread holds, too (`pendingWrite()`), and its worker takes the text in small pieces
(4 KB; SSH 32 KB). So a stop also discards what the connection has accepted but not sent (`discardPendingInput()`): on a serial line with
9600 baud, 256 KB would be more than four minutes of text after *Cancel*. A text counts as sent when the connection holds no more than 512 bytes of
it; until then the bar stays and *Cancel* works. What the operating system has taken cannot be recalled.

## Targets (Release unless said otherwise)

| | Target |
|---|---|
| S1 | Without a delay: the same bytes as 1.1 for paste, buttons and macros, written before the call returns |
| S2 | Delay per character 10 ms: no gap at the peer below 9 ms, mean at most 13 ms |
| S3 | Delay per line 100 ms: no gap below 99 ms, mean at most 110 ms |
| S4 | Lock in the middle of a line: nothing written after the lock took effect; every byte at the peer is a prefix of the text |
| S5 | 20 MB to a peer that reads 1 MB/s: at most 1 MB of it in the program's queues |
| S6 | 10 panes, 1 MB each, at once: no gap of the event loop above 50 ms |

## Tests that have to exist

A peer that records bytes and times; several panes at once with different pacing; a lock, a disconnect, a closing pane and a
transfer in the middle of a line; a reconnect after which nothing of the old text arrives; a password prompt in the middle; typing in
the middle of a line; a prompt that comes, one that does not, one that arrives in pieces; memory with a peer that does not read.
