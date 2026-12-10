# SSH keys, agent and host keys

## Authentication methods

In the session editor, choose any combination of:

* **Password** (asked at connect time, or saved in the Windows Credential Manager)
* **Key file**: an OpenSSH private key (`id_ed25519`, `id_ecdsa`, `id_rsa`). If it is protected by a passphrase,
  SecureTerminal asks for it (or uses the one saved in the Credential Manager).
* **Keyboard-interactive** (one-time codes, two-factor prompts)
* **Agent**: the keys held by the Windows OpenSSH agent (`ssh-agent` service) or by PuTTY's Pageant

From the command line: `securet ssh://user@host --ssh-key %USERPROFILE%\.ssh\id_ed25519`.

SecureTerminal does not generate keys or upload public keys yet: create keys with `ssh-keygen` (part of Windows) and
add the public key to the server's `~/.ssh/authorized_keys` yourself.

## The agent

With the agent method, SecureTerminal asks the Windows OpenSSH agent first and Pageant second. Only two requests ever
reach the agent: "list your keys" and "sign this". To make the Windows agent available, start the *OpenSSH Authentication
Agent* service and add keys with `ssh-add`.

**Agent forwarding** (a per-session option, off by default) lets programs on the server use your agent, for example to
`git pull` from another host. A server you forward to can use your keys while you are connected: enable it only for
servers you trust. Forwarded requests are filtered the same way (list and sign only; a server can never add, remove or
lock keys).

## Host keys

The first connection to a server shows its key fingerprint (SHA-256) and asks whether to trust it. Compare it with the
fingerprint the administrator gave you, or with `ssh-keygen -lf /etc/ssh/ssh_host_ed25519_key.pub` on the server.

A *changed* host key stops the connection with a red warning that shows the stored and the new fingerprint: the server
was reinstalled, or someone is intercepting the connection. *Reject (recommended)* is the default. Only after checking
the new fingerprint with the administrator choose *Replace the stored key and connect* (or *Connect once without
saving*).

Each saved session has a host-key policy: *Ask for unknown hosts* (recommended), *Trust new hosts automatically*
(changed keys are still rejected) or *Only connect to known hosts*. Known keys are kept in SecureTerminal's own
`known_hosts` file (OpenSSH format, hashed entries included) in your data folder, shown by
**Help > About SecureTerminal**; your `~/.ssh/known_hosts` is never rewritten.
