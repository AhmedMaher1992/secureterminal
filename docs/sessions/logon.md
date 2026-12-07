# Session behaviour: environment, startup command, logon actions (Phase 9)

All three are per saved SSH session (Session editor, "Logon" tab; schema v9) and are configuration only.

## Environment variables

Sent as SSH `env` requests after the PTY request and before the shell. OpenSSH accepts only names listed in the server's
`AcceptEnv`; a refused name is not an error: the shell starts without it and the pane shows which names were refused.
Names are letters, digits and `_` (not starting with a digit); values are one line, at most 4096 bytes; at most 64
variables.

## Startup command

When set, the command is run with `exec` instead of the login shell (with the same PTY); the session ends when it ends and
the pane shows its exit status. One line, at most 4096 bytes. The OpenSSH-config importer never fills it in
(`RemoteCommand` stays unsupported and is listed as such).

## Logon actions

An ordered list (at most 32 steps). Each step waits for its *expect* text (literal, or a regular expression; empty = do
not wait), then sends either text or **the session's saved secret**, optionally followed by Enter. A step has its own
timeout (0.1-600 s).

* Runs once per login, starting when the session reaches Running; an automatic reconnect is a new login and runs it again.
* Output is matched after escape sequences and carriage returns are removed; each match consumes the output up to it, so
  the next step needs new output (two identical prompts need two prompts).
* The first step that times out stops the script; the pane shows "Logon action N of M stopped: ... did not appear within
  T s" in a bar above the terminal and as a terminal note. The bar has **Cancel** while the script runs.
* Bytes are written to that pane's own transport (`TerminalSession::sendBytes`), never through the broadcast router.
* A "saved secret" step stores no text (a database CHECK enforces it); the secret is read from the Windows Credential
  Manager when the step runs and is not kept by the runner. Typing a password as plain text is possible but discouraged in
  the editor.

## Security review: logon actions

| Threat | Mitigation | Residual risk |
|---|---|---|
| Secrets stored in the session database | Saved-secret steps reference the credential store; `send_kind = 'secret'` rows cannot carry text (CHECK) | A user can still type a password into a *text* step; the editor warns against it |
| Secret sent to the wrong place | Sent only after the configured prompt matched, only to the pane's own transport, never broadcast; the step stops if no secret is saved | A server that prints the expected prompt text at the wrong moment receives the secret (as with any expect script) |
| Secret visible in logs or UI | The runner logs only "sending the saved secret"; status texts never contain it; raw terminal logging records received bytes only | The remote side may echo what it receives |
| Server output triggers actions | Only the user's configured steps run, in order, once; output is matched, never executed; patterns are validated with a match-time budget | - |
| Runaway or slow patterns | Regexes are compiled and timed against adversarial rows when saved (1 ms per 200-column row) | - |

## Tests

`test_logon` (escape stripping, split output, consumption of matches, immediate steps, saved secret fetched only when
needed, missing secret, first timeout, cancel, validation) and `test_session_behaviour_docker` (environment accepted and
refused by real `AcceptEnv`, startup command with exit status, a three-step script with the saved secret while broadcast
mode is on and a second pane stays untouched, a timeout in step 2 of 3, Cancel from the pane).
