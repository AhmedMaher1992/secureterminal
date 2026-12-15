# Session manager: active sessions, defaults, bulk edit, credential sets, imports (1.1)

Design note, written before the code (Phase 15 part 4): roadmap items A6, A7, A8 and A14.

## Active Sessions panel

A dock (**View > Active Sessions**) with one row per open pane in **every** window: session, target, state, duration,
changes in remote files that were not uploaded, window. A filter matches any column. Double click (or Enter) brings the pane
to the front, in whichever window it is. Several rows can be selected to disconnect, reconnect, close or lock (part 5) them.

* The duration counts from the moment the connection was established; it stops when the connection ends.
* *Not uploaded* counts the edited files of the SFTP browsers that belong to the same saved session.
* **Disconnect** ends the connection and keeps the pane, like a lost connection, but without automatic reconnect.
* The list is rebuilt from the controller's signals and once a second for the durations; it holds no state of its own.

## Default session

The values a new saved session starts with (**Sessions > Default Session...**): the session editor without name, folder, address
and password. One value set for all protocols. Table `session_defaults` (schema v14) holds one JSON text in the form of the
export, so it can contain no secret. It applies to **New ... Session** and to values an import does not give. It never
changes an existing session.

## Editing several sessions

Select sessions or a folder, then **Edit Several Sessions...** (context menu, or the Sessions menu). The dialog lists the
settings that can be applied; each has a check box and an editor, and **only checked settings are written**. A preview lists
every change (session, setting, before, after) before anything is stored, and says which sessions a setting does not apply to.

* All or nothing: one transaction. If one session would be invalid, nothing changes and the reason names it.
* **Undo** (**Sessions > Undo Change to Several Sessions**) puts all of them back in one step. It is refused, with the names,
  when one of them was edited or deleted since: undo must not silently overwrite later work.
* A change can make a saved password meaningless (another authentication method, a credential set). Its record stays until
  undo is no longer possible (the next such change, or the end of the program), so undo brings the password back, too. If
  the program is killed in between, the reconciliation at the next start removes it.

## Credential sets

A named pair of user name and secret that many sessions refer to (**Sessions > Credential Sets...**).

| | |
|---|---|
| Table `credential_sets` (v14) | id, name (unique), user name, kind (password or key passphrase), *always ask*, opaque reference |
| Secret | only in Windows Credential Manager, under a reference of its own, like a session's |
| Session | `sessions.credential_set_id`; the set replaces the session's own secret, and its user name where it has one. A session without a user name gets the set's when it is saved, so it stays usable when the set goes |
| *Always ask* | nothing is stored and nothing can be: a CHECK in the table refuses a reference. Every connection asks; the user name still comes from the set |
| Wrong kind | a set with a password on a session with a key file is not used; validation says so |
| Change of protocol | the reference to the set is dropped, like a session's own secret: an SSH password must not become a Telnet logon secret by accident. Choosing a set for a Telnet session on purpose is allowed; sending it still asks first |
| Deleting | in use: the question names the sessions; they keep working and ask for their password afterwards |
| Export | the set's **name** only. An import attaches a set of the same name if there is one here, and says so when there is none |
| Reconciliation | at start, as for sessions: a reference nobody uses (neither a session nor a set) is removed from the table and the store |

## Imports

No import ever reads, converts or stores a password. Every value passes the validation that the editor uses, and the
conflict choices are those of the existing session import: the preview shows what is new, already there, in conflict (*Skip*
or *Import as copy*) or invalid; nothing existing is ever replaced.

### CSV and delimited text

**Sessions > Import from > Delimited Text (CSV)...**

1. The file is read (at most 16 MiB, UTF-8 or UTF-16; anything else is read as the Windows code page, and the dialog says
   so). `textimport/DelimitedText` parses it: standard C++, quotes as in RFC 4180, bounded rows, columns and cells, fuzzed.
2. **Columns that hold passwords are dropped before anything else sees them**: a column whose heading names a password, a
   passphrase, a secret or a key is emptied in memory, shown as *not imported*, and cannot be mapped. The same for an address
   with a password in it (`user:secret@host`): the row is refused, and its text is not shown. Rows with an unknown protocol,
   an invalid port, or neither a name nor a host (`user@`) are left out and counted in the preview's notes.
3. The mapping step: which column is the name, folder (`A/B/C` makes nested folders), protocol, host, port, user name,
   notes. Known headings are recognised. The first rows are shown.
4. The usual preview.

### PuTTY

**Sessions > Import from > PuTTY Sessions...** reads `HKEY_CURRENT_USER\Software\SimonTatham\PuTTY\Sessions`, read only.
`platform/windows/PuttyRegistry` asks for a fixed list of value names and for no others; the proxy password is not among them.
SSH, Telnet, raw TCP and serial sessions are taken over. A PuTTY key file (`.ppk`) cannot be used yet: the session is
imported without it, with a note.

### SecureCRT

**Sessions > Import from > SecureCRT Settings Export (XML)...** reads the file that SecureCRT's *Export Settings* writes.

The format is not described publicly. What follows was read off exports that their owners publish on the internet, on
2026-12-15; only their structure was looked at, nothing of them is in this repository, and the test file is invented:

| Export | What it showed |
|---|---|
| a settings export of version 9.6.3 | SSH2, local shell, RDP, serial; the number of a port in decimal |
| two lab exports published by Cisco (nearly the same file, so one piece of evidence) | folders, stored passwords (skipped) |
| the test file of mRemoteNG's importer | SSH1, SSH2, Telnet, Telnet/SSL, Raw, RLogin, RDP; nested folders; notes |

All have the root `<VanDyke version="3.0">`. `<key name="Sessions">` holds folders and sessions as nested `<key>` elements; a
session has `<dword name="Is Session">1</dword>`, a folder has only keys. Read are the 16 values in `secureCrtValueNames()`
and no others: the parser skips every other element, `Password V2` among them, without looking at its text. SSH2, Telnet, Raw
and serial sessions are taken over; the others are counted in a note. A document type or entities are refused, the file may
have 64 MB, folders 32 levels.

**Not known, so not assumed:** what `Parity` and `Stop Bits` other than 0 mean. Such a session is imported with no parity and
one stop bit, and a note says to check it. A firewall or a session used as a jump host is not taken over; a note counts them.

## Targets

| | Target |
|---|---|
| M1 | Active Sessions with 100 panes: one refresh takes 5 ms or less (Release) |
| M2 | Changing one setting of 500 sessions, and undo: 1 s or less each (Release) |
| M3 | A CSV file with 10,000 rows: parsed and ready for mapping in 500 ms or less (Release) |
