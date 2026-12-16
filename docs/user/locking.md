# Locking and the scratchpad

## Lock a session, a window or everything

Lock a session when you leave it open for a moment and nobody should type into it or read it. The connection stays up.

| To lock | Choose |
|---|---|
| the session in front | **File > Lock Session...**, or *Lock Session...* in the context menu of its tab or terminal |
| several sessions | select them in **View > Active Sessions** and click *Lock...* |
| this window | **File > Lock Window...** |
| every window | **File > Lock All Windows...** |

Enter a password twice and click **Lock**. To go on, enter the password in the locked session or window.

While a session is locked, nobody can type, paste, close, move, clone or reconnect it, and macros, buttons and broadcast do not
reach it. With *Hide the output while it is locked* the terminal's text is not shown, cannot be copied or searched, and is not
read out by a screen reader. What arrives meanwhile is there when you unlock, and a running log goes on.

SecureTerminal cannot be closed while something is locked. Signing out of Windows is not held up.

### Questions while it is locked

A connection that is made again may need an answer: a new or changed host key, a password, a code. Nobody can give one while
the session is locked. SecureTerminal ends the attempt without accepting, sending or storing anything, and connects again
when you unlock; then it asks you as always. A question that is open when the lock starts is closed the same way.

A transfer that a server offers, and the question whether to receive a file, wait for you, too. The program on the server may
give up before.

If you were recording a macro, the recording ends with the lock. SecureTerminal shows you what it has after you unlock.

### What to know about the password

* It is only for this lock. SecureTerminal does not store it anywhere.
* After three wrong passwords you have to wait, longer each time, up to one minute.
* **A forgotten password cannot be recovered.** End SecureTerminal in the Task Manager; its connections end, too.

### What a lock does not do

It does not replace locking Windows (the Windows key and L). Somebody who can use your Windows account can end SecureTerminal
and start it again, use your saved passwords and read your log files.

## Scratchpad

**File > New Scratchpad** opens a tab for notes and commands you want to keep at hand. **File > Open Text File...** opens a text
file of up to 5 MB in one. Ctrl+S saves, **File > Save Scratchpad As...** saves under another name, and **Edit > Find in
Terminal...** finds text in it, too.

* A star behind the name means that there are changes you did not save. SecureTerminal asks before it closes such a tab. If you
  sign out of Windows without saving, nothing holds you up: SecureTerminal keeps a copy of that text in a file that only you can
  open, and offers it at the next start. The copy is deleted when you have chosen *Open* or *Discard*.
* Snapshots and the restored workspace bring a scratchpad back with its file. SecureTerminal stores the file's path, not the
  text (except for the copy above). A scratchpad you never saved does not come back.
* Broadcast, macros and buttons never write into it. To send text to a terminal, copy and paste it.
