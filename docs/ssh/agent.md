# SSH agent on Windows (Phase 9)

## What is supported

| Agent | How it is reached | Tested with |
|---|---|---|
| Windows OpenSSH agent (`ssh-agent` service) | named pipe `\\.\pipe\openssh-ssh-agent` | the protocol path with a scripted pipe agent; the real service is disabled on the development machine |
| Pageant (PuTTY) | `WM_COPYDATA` to the "Pageant" window with a named file mapping (PuTTY's protocol, 8 KiB limit) | a fake Pageant window in `test_agent`; no real Pageant was available |
| Any agent on a local named pipe | `SECURETERMINAL_AGENT_PIPE=\\.\pipe\<name>` (diagnostics; validated, local pipes only) | `tests/ssh/fake_agent.py` |
| AF_UNIX agent socket | `SSH_AUTH_SOCK` or `agentSocketPath`, as before (libssh itself) | unchanged |

Order for the "Agent" authentication method: an explicit socket path; else the in-process bridge to the OpenSSH pipe, then
Pageant; `SSH_AUTH_SOCK` is used when neither Windows agent answers. Jump hops authenticate the same way.

## Decision: an in-process bridge (recorded in [decisions.md](../decisions.md))

libssh 0.11 talks to an agent only through a socket: an AF_UNIX path, or a connected descriptor given with
`ssh_set_agent_socket()`. Options evaluated:

| Option | Verdict |
|---|---|
| AF_UNIX listener in a private directory pointed to by `SSH_AUTH_SOCK` | Rejected: any process of the user can connect to the path while it exists (Windows AF_UNIX has no peer-credential check in libssh's code path), and it is a file left behind on crash |
| Speak the agent protocol ourselves and sign through libssh's internals | Rejected: libssh has no public "sign this with an external signer" API for user authentication; it would mean patching libssh |
| Patch or fork libssh to open named pipes | Rejected: a fork of the TLS/SSH stack to maintain; Pageant would still need separate code |
| **Connected loopback socket pair inside the process, one end handed to libssh, the other served by a bridge thread** | **Chosen.** The listener exists only until our own connection is accepted, a connection whose remote end is not our client socket is closed (`net::loopbackPair()`, hardened in this phase), and nothing remains for another process to reach |

`ssh/agent/AgentBridge` serves the bridge end: it reads framed requests, passes on only *list identities* (11) and
*sign* (13) and answers everything else with `SSH_AGENT_FAILURE` itself; agent I/O is bounded by a timeout (30 s) and
by the session's stop token. libssh's own agent code calls blocking `recv`/`send` and treats "would block" as an error on
Windows, so its end is blocking with `SO_RCVTIMEO`/`SO_SNDTIMEO` set just above the request timeout.

## Agent forwarding

Per saved SSH session, off by default (schema v8, "Forward the SSH agent to this server" with a warning in the session
editor). An OpenSSH-config import never turns it on; `ForwardAgent yes` produces an import warning instead.

* The terminal channel sends `auth-agent-req@openssh.com` after the PTY request and before the shell. libssh sends it
  without asking for a reply, so the client cannot tell a refusing server (`AllowAgentForwarding no`) from one that never
  uses the agent; the notice therefore says "requested", and the pane says "in use" only once the server opens an agent
  channel.
* libssh built without server support (as here) never runs its client callback for incoming `auth-agent@openssh.com`
  channels; the request sits in its message queue. The worker pops it with `ssh_message_get()` (non-blocking on this
  session) and accepts it, at most 16 open at once; extra ones are accepted and closed at once.
* Each forwarded channel gets its own agent connection on a separate thread (`ForwardedAgent`), so a slow agent
  (confirmation prompt, smart card) never stalls terminal output. The same filter applies: only listing and signing.
* Indicator: a red line above the terminal ("Agent forwarding requested" / "Agent forwarding in use ... (N requests)")
  while the connection lasts, plus terminal notices when forwarding is requested and when the server first uses it.
* SFTP browsers and forwarding connections never forward the agent; jump hops never receive it.

## Security review: agent forwarding

| Threat | Mitigation | Residual risk |
|---|---|---|
| A compromised or malicious server uses the forwarded agent to log in elsewhere as the user | Off by default, per session, warning in the editor, visible indicator while connected, never enabled by import | While forwarding is on and the session is connected, root on that server can request signatures for any key in the agent. This is inherent to agent forwarding; use ProxyJump instead where possible |
| The server changes the agent (adds keys, removes all keys, locks it, uses extensions) | Requests other than 11/13 are answered with FAILURE in SecureTerminal and never reach the agent (tested: `ssh-add -D` from the server returns 1, the agent never sees request 19) | None known |
| Another local process reaches the user's agent through SecureTerminal | No listening socket remains; the loopback pair rejects foreign connections; pipes are opened with `SECURITY_IDENTIFICATION` (the pipe server cannot impersonate us); Pageant's exchange mapping is owned by and readable only by the user | A process of the same user can always talk to the user's agent directly; SecureTerminal does not change that |
| A hung or hostile agent stalls the client | Per-request timeout (30 s), stop token, 256 KiB message limit, malformed lengths close the connection; forwarded requests run on their own thread | A slow agent delays that one authentication or that one forwarded request |
| Resource exhaustion through many forwarded channels | At most 16 concurrent agent channels per session; one request in flight per channel | - |
| Key material in logs | The bridge never logs message contents; request buffers are wiped after use | Signatures and public keys pass through process memory |

## Tests

* `test_agent` (no Docker): framing across arbitrary splits, size limits, the request filter, pipe path validation,
  identities parsing; against the scripted pipe agent: list and sign on one connection, refusal, a slow agent bounded by
  the timeout (853 ms for an 800 ms limit) and by stop (372 ms), disconnect mid-request, a malformed length; Pageant's
  WM_COPYDATA transport against a fake Pageant window (8 KiB limit enforced locally); the bridge answering libssh and
  refusing requests 17/19/22/27 without forwarding them.
* `test_agent_docker` (Docker): login with a key only the agent holds; with forwarding on, `ssh` inside container A
  logs in to container B (reachable only from A's network) through the forwarded agent, `ssh-add -l` lists the key and
  `ssh-add -D` is refused; without the opt-in there is no `SSH_AUTH_SOCK` and the hop is denied; a server with
  `AllowAgentForwarding no` never uses the agent; the pane indicator in a real workspace.
