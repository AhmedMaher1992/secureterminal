#pragma once

#include <QList>
#include <QString>
#include <QStringList>

#include "ui/Scratchpad.h"

namespace st::ui {

/// Text of scratchpads that was not saved when Windows ended the session (docs/workspace/scratchpad.md). It is written then
/// and only then, into files of the data folder that only the current user can open, offered at the next start, and deleted
/// once the user has answered. Nothing else of a scratchpad's text is ever stored by the program.
struct RecoveredScratchpad {
    QString path;  // the file it was opened from or saved to; empty: never saved
    ScratchpadText text;
};

/// Writes the texts on a thread of its own and waits for it for `waitMs` at most, so a slow disk never holds up signing out.
/// Returns the file, or an empty string when nothing could be written in that time.
QString writeScratchpadRecovery(const QString& dataDir, const QList<RecoveredScratchpad>& texts, int waitMs = 2000);

struct ScratchpadRecovery {
    QList<RecoveredScratchpad> texts;
    QStringList files;  // what to remove after the answer
};
/// What earlier sessions left. A file that cannot be read as one of ours is ignored and kept.
[[nodiscard]] ScratchpadRecovery readScratchpadRecovery(const QString& dataDir);
void removeScratchpadRecovery(const ScratchpadRecovery& recovery);

}  // namespace st::ui
