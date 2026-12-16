# Commands

A command is a name for something you send often: a text of one or several lines, or a macro. The same commands are in the Command
Manager and on the button bars; a change in one place shows in the other.

## The Command Manager

**View > Command Manager** shows your commands in folders, and every macro in the last group. Type in the filter to find one by its
name, its text or its folder.

* Double-click a command, or press Enter, to run it. It goes to the pane in front.
* *New* creates a command or a folder. Right-click for everything else: edit, delete, move to another folder, rename a folder.
  Commands can be dragged, too.
* Deleting a folder asks whether its commands go with it or move to another folder.

Buttons from an earlier version are in the folder *Button Bar*.

## Where a command goes

Most commands go to the pane in front, and only there. In the editor, *Goes to* offers other targets: *Panes I choose each
time*, *This window* or *All windows*. Then the list of panes opens **every time** before anything is sent. Take the check mark from a pane that
should not get it. Locked sessions are not in the list.

A command that belongs to a saved session can only be run in a pane of that session.

## Several button bars

Every folder can be shown as a bar: choose it in **View > Button Bars**, or right-click the folder in the Command Manager. Each
window has its own choice, and it comes back with the window. Bars can be dragged to any edge of the window.

## The command window

**View > Command Window** is an editor for text that you want to look at before it goes out. Choose what is sent (everything, the
selection, or the line with the cursor) and where to: the pane in front, the sessions selected in *Active Sessions*, the visible ones,
or all. The button says how many sessions will get it. Ctrl+Enter sends.

Ctrl+Up and Ctrl+Down bring back what you sent before. This history is gone when SecureTerminal closes, unless
you switch on *Keep the History After Exit* in the history menu. Then it is stored in a file that only your Windows account can open.
Switch it off again and the file is deleted.

What you send while a session asks for a password or a code is not kept in the history. SecureTerminal recognises such questions by
their text ("Password:", "Verification code:" and the like). An unusual question may not be recognised: do not type passwords here.

### Send keys immediately

With *Send Keys Immediately* every key goes to the chosen sessions at the moment you press it, as if you typed in all of them. The
window turns red and says how many sessions receive your keys. It ends when you

* press the button again, or Esc twice quickly,
* click somewhere else,
* lock one of the sessions.

While one of the sessions asks for a password, your keys go only to the pane in front.

## Exporting and importing

**Sessions > Export Sessions...** contains commands and their folders. When you import a file, the preview shows what each command
would send. Importing never runs anything. A command that went to a whole window or to all windows asks for the panes after the
import.
