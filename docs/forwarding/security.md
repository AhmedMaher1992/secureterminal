# Forwarding and jump-host security

## Bind addresses
* Defaults are loopback (`127.0.0.1`). A non-loopback bind (`0.0.0.0`, `::`, a LAN address, or `*` for a remote forward)
  is rejected by `validate()` unless the rule has `allowExternalBind`, checked in the service, the database layer
  (stored rules that violate it are skipped on load) and the rule dialog (which warns).
* Bind addresses must be IP literals. Listeners use `SO_EXCLUSIVEADDRUSE` so no other process can share the port.
* Remote forwards are subject to the server's policy (`GatewayPorts`, `AllowTcpForwarding`). A rejection is reported as
  `ForwardRejected`; a rule is `Active` only after the server accepted it.

## SOCKS5
* Anyone who can reach the listener can make the SSH server connect anywhere the server can reach. That is why the
  default bind is loopback and why connections are capped (128 total, 64 per rule) with a 10 s handshake timeout and a
  600-byte handshake limit. No authentication method other than "none" is offered; SOCKS4, BIND and UDP ASSOCIATE are refused.
* Domain names are resolved by the SSH server, not locally (no local DNS leak).

## Host keys and credentials
* Every hop and the target use `SshHandshake::verifyHostKey` and the same `HostKeyStore`. A changed key is rejected before
  any credential is sent; under `Strict`, unknown keys are rejected. Errors name the hop ("Jump host 2/3 (host): ...").
* Secrets come from the credential store per hop (`savedSessionId`) or from prompts; they travel as `SecureString`,
  are consumed once and never persisted. The database stores only opaque references.
* Agent forwarding is not implemented and `ForwardAgent` from an import is only recorded as a warning.

## OpenSSH import
* The importer only reads text. `ProxyCommand`, `LocalCommand`, `KnownHostsCommand`, `Match exec` are parsed, reported as
  unsupported and **never executed**: they run arbitrary commands through a shell, which an import must not trigger.
  A host that relies on `ProxyCommand` imports as a direct connection with a warning.
* Environment variables are not expanded; `Include` loops, deep nesting, huge files and too many files are bounded.
* `StrictHostKeyChecking no` is not imported: imported sessions use the default (ask) policy.
* Imported forwarding rules are disabled and the session's "start forwarding on connect" stays off, so importing never opens a port.

## Logging
Logged: lifecycle, rule ids/names, endpoints, error text, counters. Never logged: passwords, passphrases, key material,
forwarded payload (verified by a sentinel scan in `test_forwarding_service` and `test_jump_hosts`).

## Resource exhaustion
See the limits table in architecture.md. Buffers are bounded per stream and in total; new connections beyond a limit are
refused, existing ones are unaffected; the service's command queue is bounded.
