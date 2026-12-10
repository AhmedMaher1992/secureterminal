# Port forwarding and jump hosts

## Forwarding

**Sessions > Port Forwarding for Selected Session...** (or the **Port Forwarding** dock) edits a saved SSH session's
rules:

| Type | What it does | Example |
|---|---|---|
| Local | A port on this computer reaches a host and port seen from the server | `127.0.0.1:15432 -> db.internal:5432` |
| Remote | A port on the server reaches a host and port seen from this computer | server `:8080 -> 127.0.0.1:3000` |
| Dynamic (SOCKS5) | A SOCKS5 proxy on this computer; each connection goes out from the server | `127.0.0.1:1080` |

Listeners bind to `127.0.0.1` unless you choose another address: other computers on your network cannot use your
forwards unless you allow it. Each rule can be started and stopped on its own; the dock shows each listener and its active and total connections.
Forwards can reconnect with the session.

## Jump hosts (ProxyJump)

A session can reach its server through one or more jump hosts, in order, each with its own user and authentication.
Every hop verifies its host key like a direct connection. OpenSSH `ProxyJump` lines are imported by
**Sessions > Import OpenSSH Configuration...**; `ProxyCommand` is never run.
