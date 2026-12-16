# Anti-idle (1.2)

Design note, written before the code (Phase 16 part 5): roadmap item B8. Some servers, shells and firewalls end a session when nobody has
typed for a while. The keepalive of SSH and Telnet keeps the *connection* open but is not input, so it does not help against a shell's
`TMOUT` or a device's `exec-timeout`.

A session can send a text after N seconds in which nothing was sent to it.

| Setting | |
|---|---|
| On or off | off by default, per session; also in the default session and in *Edit Several Sessions* |
| Seconds | 10 to 86,400; 120 at first |
| Text | up to 255 characters, with escapes: `\r` Enter, `\n`, `\t`, `\b`, `\e` Escape, `\\`, `\xHH`, `\uHHHH`. An unknown escape is an error. Space and Backspace (`\x20\b`) at first: nothing is left on a command line |

## Rules

* **Anything** that is sent starts the time again: keys, paste, macros, commands, files.
* Not sent, and the time starts again, while the session asks for a password or a code, while output is still being worked through,
  during a file transfer, while the send queue is busy, while a macro or logon actions run, and while the session is not connected.
* It goes on while the pane is **locked**, like the keepalive: the user decided it before locking, and it cannot be changed while locked.
* It goes into its own session only, never through broadcast. It is not recorded into macros and not part of any history.
* An **import switches it off** and says so: a file from elsewhere must not make a session type by itself.

## Security review

| Threat | Mitigation |
|---|---|
| A text that does harm is typed without anybody there | off by default; switched off by an import, with a note; the editor shows the text and says that it is typed into whatever runs there |
| It answers a password prompt | not sent at a detected prompt or while output is unread |
| A secret as the text | stored in clear text like a macro; the editor says so |

## Target

| | Target |
|---|---|
| A1 | Sent N to N + 1 seconds after the last input; never earlier |
