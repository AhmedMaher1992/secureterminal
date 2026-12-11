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
* **Resume**: a transfer that stopped (cancelled, connection lost) continues where it stopped when you start it again,
  if the source has not changed since; otherwise it starts over. Partial downloads are kept as hidden `.stpart` files
  until they are complete.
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
server never has a half-written file, and the file keeps its permissions (a script stays executable).

If the connection is lost during an upload, the file on the server keeps its previous content; the upload is retried
when the browser has reconnected.

The private folder is deleted when you close the SFTP browser, or at the next start if SecureTerminal did not end
normally. Save your work in the editor before you close the browser. Files whose names Windows cannot hold safely
(see above) cannot be edited this way.
