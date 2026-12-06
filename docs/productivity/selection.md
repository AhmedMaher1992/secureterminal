# Selection and clipboard

Terminal selection is cell based and supports character, word, line, and rectangular selection. Wide cells are selected as terminal cells, not UTF-8 bytes; copied text is reconstructed from the engine's cell and cluster data. Combining marks are retained where the engine has stored them. Full grapheme segmentation, bidi reordering, and Arabic shaping remain outside the current engine.

Use Ctrl+Shift+C or the context menu to copy. Ctrl+C copies when a selection exists and otherwise remains available to the terminal as an interrupt. Ctrl+V and Shift+Insert paste. A multi-line paste asks for confirmation by default; selecting **Don't ask again** disables that prompt through the application settings. Single-line paste is not prompted. Clipboard contents are read only after an explicit paste action; they are never sent automatically.

Copying does not currently perform secret detection or clear the system clipboard later. Clipboard history behavior is controlled by Windows and is not changed by this application.
