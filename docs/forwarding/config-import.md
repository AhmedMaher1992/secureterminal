# OpenSSH configuration import

File > Import (Sessions menu) > OpenSSH Configuration... parses `%USERPROFILE%\.ssh\config` or a chosen file, lists the
concrete `Host` aliases, and imports the selected ones into the application's own database. Nothing is written back.

## Parser
Comments, blank lines, `key value`, `key=value`, double quotes (with `\"`/`\\`), case-insensitive keywords, UTF-8 BOM,
CRLF. Directives before the first `Host` are global. `Host` patterns support `*`, `?` and `!negation` (a negated match
always excludes). `Match` supports `all`, `host`, `originalhost` (and `!`); other criteria and `exec` skip the block with
a warning. **First value wins** for ordinary keywords in file order; `IdentityFile`, `LocalForward`, `RemoteForward`,
`DynamicForward` accumulate. `Include` accepts absolute, `~` and relative (to `~/.ssh`) paths and wildcards (lexical
order), is expanded in place, and is bounded (depth 8, 200 files, 1 MiB per file) with loop detection. Diagnostics carry file and line.

## Imported directives
HostName (`%h`), User, Port, IdentityFile (`~`, `%d %h %r %u %p`), IdentitiesOnly, PreferredAuthentications,
PasswordAuthentication, KbdInteractiveAuthentication, PubkeyAuthentication, ProxyJump (structural, resolved through Host
blocks), LocalForward, RemoteForward, DynamicForward, ForwardAgent (recorded, warned), RequestTTY, ServerAliveInterval,
ServerAliveCountMax. Everything else known is listed as unsupported; unknown keywords are listed as unknown.

## Conflicts
Per run: Skip (default), Create copy ("name (2)"), Replace (updates configuration, keeps the session id and stored
credential). Credentials are never created or changed. Jump hops that match an existing/just-imported session by host
and port reference it, so its stored credential is reused.

## Limits of the mapping
Only the first IdentityFile becomes the session's key; `PreferredAuthentications` is shown but not applied; `ProxyCommand`
hosts import as direct with a warning; wildcard-only blocks supply defaults and are not sessions.
