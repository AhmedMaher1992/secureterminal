# SFTP

* **Tab > Open SFTP for This Connection** opens a file browser for the SSH connection in the active pane;
  **Sessions > Open SFTP for Selected Session** opens one for the session selected in the Sessions dock. The browser
  appears in the **SFTP** dock and uses its own SSH connection (the terminal is not disturbed).
* Navigate with double-click, the path field, *Up* and *Refresh* (F5). *New folder...*, *Rename...* (F2), *Delete...*
  (Del) and *Permissions...* are in the right-click menu.
* **Upload**: drag files or folders from Explorer onto the browser, or use *Upload files...* / *Upload folder...*.
  **Download**: drag entries to Explorer or a folder, or use *Download...*. Several transfers run at the same time; each
  shows progress and can be cancelled.
* An existing file is never replaced without asking: choose *Overwrite*, *Skip* or *Keep both (rename)*, which numbers
  the new file.
* **Resume**: a transfer that a lost connection interrupted continues where it stopped when the browser has reconnected,
  if the source has not changed since; otherwise it starts over. The partial file is kept under a name that starts with
  a dot and ends in `.stpart` until then. A transfer you cancel is removed.
* **Permissions**: a file that is replaced keeps its permissions, on the server and on this computer. Until the new
  content is complete, the old file stays in place and only you can open the new one. If the old permissions cannot be
  restored (some servers refuse it), the transfer's *Status* says so and the file stays readable only by your account.
* Remote names that Windows could misread (device names such as `CON` or `COM1`, names with `:`, `*`, `?`, trailing dots
  or spaces) are refused, not altered.

## Editing a remote file

Right-click a file and choose **Edit**. SecureTerminal downloads it into a private folder that only your Windows
account can open (`%TEMP%\SecureTerminal-edit-...`) and opens it in your text editor: the program you chose in
*Editor for remote files* in **Tools > Options...**, or else the program Windows uses for `.txt` files. The file is never
opened with the program for its own type, so a `deploy.bat` opens in the editor and is not run.

Every time you save, the file is uploaded again (the status bar says *Uploaded ...*). Saving without changes uploads
nothing. Before each upload SecureTerminal checks whether the file on the server was changed by someone else since you
opened it; if so, you choose **Overwrite the Server's Version** or **Keep the Server's Version** (nothing is uploaded and
your copy stays open). The upload goes to a temporary name next to the file and then replaces it in one step, so the
server never has a half-written file, and the file keeps its permissions (a script stays executable). If the server
refuses to restore them, the status bar says so, and only your account on the server can open the file.

If the connection is lost during an upload, the file on the server keeps its previous content; the upload is retried
when the browser has reconnected.

Until the upload is done, the new content is readable only by your account on the server: the temporary file is created
for you alone and gets the file's own permissions just before it replaces the file.

**Closing with changes that were not uploaded.** If you close the SFTP browser's tab, or SecureTerminal itself, while an
edited file has changes that are not on the server (an upload failed, the connection is down, or you kept the server's
version), you are asked first:

* **Upload Now** uploads them (the usual question comes if the server's version changed) and then closes;
* **Save Copies...** saves them in a folder you choose (a file that is already there is never replaced: the copy is
  called, for example, `notes (2).txt`) and then closes;
* **Discard Changes** deletes your local copies and closes;
* **Cancel** closes nothing.

The private folder is deleted when you close the browser and nothing in it is unsaved. If SecureTerminal ends without
being able to ask (it crashed or was ended by Windows), the changed files stay in the folder, and the next start offers
them: **Save Copies...**, **Discard** or **Decide Later** (they are offered again next time). Files whose names Windows
cannot hold safely (see above) cannot be edited this way.
