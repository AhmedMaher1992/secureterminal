#pragma once

#include <QString>

namespace st::ui {

/// The text a tab shows for a pane title (Phase 12). Windows console programs set the title to the full path of the
/// executable ("C:\WINDOWS\system32\cmd.exe", "Administrator: C:\...\powershell.exe", "C:\...\cmd.exe - ping host"),
/// which made every local tab show a long path. A title that starts with an absolute Windows path (drive letter or UNC)
/// is shown with the file name instead, without ".exe"; whatever follows the path (" - ping host") is kept, and so is a
/// prefix ending in ": " ("Administrator: "). Any other title is returned unchanged. The tab's tooltip shows the full
/// title.
[[nodiscard]] QString shortTabTitle(const QString& title);

}  // namespace st::ui
