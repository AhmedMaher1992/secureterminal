# SSH keys, agent and host keys

## Authentication methods

In the session editor, choose any combination of:

* **Password** (asked at connect time, or saved in the Windows Credential Manager)
* **Key file**: an OpenSSH private key (`id_ed25519`, `id_ecdsa`, `id_rsa`). If it is protected by a passphrase,
  SecureTerminal asks for it (or uses the one saved in the Credential Manager).
* **Keyboard-interactive** (one-time codes, two-factor prompts)
* **Agent**: the keys held by the Windows OpenSSH agent (`ssh-agent` service) or by PuTTY's Pageant

From the command line: `securet ssh://user@host --ssh-key %USERPROFILE%\.ssh\id_ed25519`.

## Creating a key

**Tools > Generate SSH Key...** creates a new key pair:

1. Choose the type: **Ed25519** (recommended) or RSA 3072/4096 for servers that do not accept Ed25519. RSA 4096 takes a
   few seconds.
2. Enter a passphrase twice. It protects the private key file; SecureTerminal does not store it. You can choose
   *Do not encrypt the private key*, but you are warned first: anyone who gets a copy of an unencrypted key can log in
   with it.
3. Choose where to save it (default `%USERPROFILE%\.ssh\id_ed25519`). The private key is written in OpenSSH format to a
   new file that only your Windows account can open; the public key is saved next to it with `.pub` added. An existing
   file is never replaced: if the name is taken, choose another one (the dialog suggests `id_ed25519_2` and so on).

Afterwards the dialog shows the key's fingerprint and the public key line, each with a Copy button.

**How the key file is encrypted.** SecureTerminal uses libssh to write the key, and libssh always encrypts it with
**aes128-cbc** and the bcrypt key derivation with **16 rounds**; it cannot be told to use more. That is the same file
format OpenSSH reads, but the current `ssh-keygen` default is stronger (aes256-ctr), and more rounds make guessing your
passphrase slower if someone gets a copy of the file. To re-encrypt the key with OpenSSH (Windows includes it), run in
a terminal, with the path the dialog showed:

```
ssh-keygen -p -a 100 -f %USERPROFILE%\.ssh\id_ed25519
```

It asks for the old passphrase and a new one (you can enter the same one again). SecureTerminal logs in with the
re-encrypted key as before (tested). The dialog shows this command with the key's path.

## Putting the public key on a server

* In the key dialog, pick a saved SSH session under **Saved session** and click **Install on Server...**, or
* in an SFTP browser, right-click and choose **Install public key...**, then pick the `.pub` file.

SecureTerminal connects over SFTP with the session's current login and adds the key as one new line at the end of
`~/.ssh/authorized_keys`. It creates `~/.ssh` (permissions 700) and the file (600) if they do not exist, never changes
or reorders the lines already there, and adds nothing if the key is already present. If other accounts can write the
file, you are told, because OpenSSH then ignores it; the permissions themselves are left as they are.

After a key generated in the dialog is installed, SecureTerminal offers to use it for that saved session from now on.
If you agree, the session switches to key-file authentication with the new file, and a passphrase saved for the old key
is deleted. You are asked for the new passphrase at the next login and can save it there.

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
