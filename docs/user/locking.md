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
  sign out of Windows without saving, the changes are lost.
* Snapshots and the restored workspace bring a scratchpad back with its file. SecureTerminal stores the file's path, never the
  text. A scratchpad you never saved does not come back.
* Broadcast, macros and buttons never write into it. To send text to a terminal, copy and paste it.
