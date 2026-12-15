# Scratchpad (1.1)

Design note, written before the code (Phase 15 part 5): roadmap item A12.

A tab with a plain text editor for notes and commands: **File > New Scratchpad**. It is a pane like any other, so it can be
split, moved, locked and listed, but it has no connection and is never a target of broadcast, macros
or buttons. Text reaches a terminal only by copy and paste, with the usual question about several lines.

* **Files.** **File > Open Text File...**, *Save* and **File > Save Scratchpad As...** (<kbd>Ctrl+S</kbd> while the editor has the focus). UTF-8; a byte-order mark and the
  line ends of an opened file are kept. At most 5 MiB; a file that is not text is refused. Saving replaces the file only when
  the new content is completely written (QSaveFile). If the file was changed by another program meanwhile, it asks.
* **Find** with the bar at the bottom: next, previous, case.
* **Unsaved text is never lost silently.** Closing the tab, the window or the program asks: save, discard, cancel. The tab's
  title shows a star.
* **Nothing of the text is stored by SecureTerminal.** The stored workspace and snapshots contain the *path* of the file, so
  a scratchpad comes back with its file; one that was never saved is left out and counted as such. Nothing of it goes into
  the log. Ending the Windows session is never held up, so unsaved text is lost then.
* The text is data: nothing in it is run, no link is followed.

| | Target |
|---|---|
| N1 | Opening a 5 MiB file: 500 ms or less (Release); a letter typed at its end: 16 ms or less |
