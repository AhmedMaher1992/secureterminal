# Session export and import (Phase 9)

File → Export Sessions writes a versioned JSON file (`"format": "securet-sessions", "version": 5`; version 2 adds Telnet, serial and raw TCP sessions, version 3 macros and
buttons (see macros.md) and a file-local key per session, version 4 tab colours and credential sets by name, version 5 send delays, anti-idle (always switched off by an import) and
the folders and targets of [commands](../productivity/commands.md); older files are still read) with folders,
sessions (including environment, startup command, logon actions, forwarding rules and jump chains) and terminal profiles
(including highlighting rules). File → Import Sessions reads one, shows a preview, and writes only after **Import**.

## What an export contains

* Everything that is configuration: names, folder tree, hosts, ports, user names, key **paths**, policies, profiles.
* Never: passwords, passphrases, credential references (`credentialRef`), hop credential references, the id of the
  saved session a hop came from, database ids or timestamps. A logon step that sends the saved secret is exported as that
  kind of step only; after an import the secret has to be saved again on the new machine.

## What an import does

1. **Parse strictly** (`parseExport`): at most 16 MB, the exact format name and version 1, 2 or 3 (a newer version is refused with
   that reason), every field type-checked and length-limited, enums only from the known values, ports and counts in
   range, folder parents must exist and must not form a cycle, profile names unique. The first problem rejects the whole
   file with a message; nothing is half-read.
2. **Preview** (`planImport`, Import Sessions dialog): every folder, profile and session with a status:
   *New*; *Already there* (a folder path that exists is reused; an identical profile is reused); *Conflict* (a session
   with the same name in the same folder, or a different profile with the same name), default action **Skip**, which
   the user may switch to **Import as copy** ("name (imported)"); *Invalid* (fails the application's own validation,
   e.g. a host name starting with `-`), never imported.
3. **Apply** (`applyImport`): creates only what the plan says, parents before children; existing data is never replaced
   or edited.

Security defaults applied on the way in: imported forwarding rules are **disabled** and "start forwarding on connect" is
off; **agent forwarding is switched off** (both noted in the preview).

## Security review: import

| Threat | Mitigation | Residual risk |
|---|---|---|
| A crafted file executes something | Nothing in a session is executed by the import; values go through the same validation as the editor (host names cannot start with `-`, no control characters, ...). Startup commands and logon actions only run when the user opens the session, as configured data | A user importing a stranger's file gets that file's startup command and logon steps; the preview lists the sessions, not every field |
| Silent overwrite of existing sessions | Conflicts default to Skip; "Import as copy" renames; no replace path exists | - |
| Listeners or agent exposure from imported sessions | Forwarding rules disabled, autostart off, agent forwarding off | - |
| Secrets leaking through exports | Exports contain no secrets or credential references (tested by searching the file for the secret and the reference) | Key file paths and user names are exported |
| Parser crashes, hangs or memory blow-up | 16 MB limit, per-list limits (5000 folders, 20000 sessions, 500 profiles), cycle detection, strict types; 20,000 mutated exports parsed in ~3.2 s (Debug) without a crash, and every session that reached the database passed validation with forwarding and agent forwarding off | Qt's JSON parser itself is trusted |

## Tests

`test_portability`: round trip through a second database (folders, profile with highlight rules, environment, logon
actions, forwarding rule, jump chain), no secret or reference in the file, conflicts skipped unless copied, rejection
messages for invalid JSON, wrong format, newer version, folder cycles, out-of-range and wrongly typed values, missing
folders, oversized files, secret text in a saved-secret step, and a 20,000-iteration mutation fuzz. `test_session_ui`
drives the preview dialog.
