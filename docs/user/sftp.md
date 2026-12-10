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

Editing a remote file in place is not supported yet: download it, edit, and upload it again.
