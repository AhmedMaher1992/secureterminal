# Managing many sessions

## Active Sessions

**View > Active Sessions** lists every open session in every window: where it leads, its state, how long it has been
connected, edited files that were not uploaded yet, and its window. Type in the filter to find one; double-click it and it
comes to the front, whichever window it is in.

Select one or several with the Ctrl or Shift key and choose *Disconnect*, *Reconnect* or *Close*. *Disconnect*
ends the connection and keeps the pane with its text; SecureTerminal does not reconnect by itself afterwards.

## Change a setting in several sessions

1. In the **Sessions** panel, select the sessions, or a folder for everything in it.
2. Choose **Sessions > Edit Several Sessions...**.
3. Check the settings to change and give their new values. Settings you do not check stay as they are.
4. The list below shows every change before it is made. Click **Apply**.

Either all sessions are changed or none. **Sessions > Undo Change to Several Sessions** takes the last such change back, as
long as none of the sessions was edited or deleted since and SecureTerminal was not closed.

Names, folders, hosts and passwords belong to one session and are not in this dialog.

## Default session

**Sessions > Default Session...** sets what a new session starts with, for example port, user name, keepalive or tab colour.
It does not change sessions you already have. *Use Built-in Values* resets it.

## Credential sets

A credential set is a user name and a password (or a key's passphrase) that several sessions share. When the password
changes, you change it once.

* Create sets in **Sessions > Credential Sets...**. The password is kept only in the Windows credential store.
* Choose the set in the session editor, page *Authentication*. The session then uses the set's password instead of one of its
  own, and the set's user name if it has one.
* With *Always ask; never store it*, the set holds only the user name, and every connection asks for the password.

When you delete a set that is in use, SecureTerminal lists the sessions first. They stay and ask for their password from then
on. An export of sessions contains the name of the set and nothing else of it.

## Import sessions from other programs

No import takes over passwords. Each one shows a preview first and never replaces a session you already have.

### CSV and other delimited text

1. Choose **Sessions > Import from > Delimited Text (CSV)...** and a file.
2. Say what each column is. Known headings such as *Hostname* or *Port* are recognised. `A/B` in the folder column makes folder
   B in folder A.
3. Click **Preview...**, check the list and click **Import**.

Columns that hold passwords or keys are emptied as soon as the file is read and cannot be chosen. A row with a password in its
address (`user:password@host`) is left out.

### PuTTY

**Sessions > Import from > PuTTY Sessions...** reads the saved sessions of your Windows account: SSH, Telnet, raw and serial.
PuTTY key files (`.ppk`) cannot be used yet: the session is imported without the key, and the key's path is in its notes.

### SecureCRT

1. In SecureCRT, choose *Export Settings* in its *Tools* menu and save the XML file.
2. Choose **Sessions > Import from > SecureCRT Settings Export (XML)...** and that file.
3. Check the list and click **Import**.

SSH2, Telnet, raw and serial sessions are taken over with their folders, user names, ports and notes. Not taken over:
passwords, key files, logon scripts, port forwardings and sessions of other kinds (SSH1, RLogin, RDP). If a session connected
through a firewall or another session, or a serial session uses parity, a note tells you to check it. The XML file itself can
contain stored passwords, so delete it when you are done.
