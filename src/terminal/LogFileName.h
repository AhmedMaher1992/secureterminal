#pragma once

#include <QDateTime>
#include <QString>

namespace st::terminal {

/// Expands a terminal-log file name template:
///   %H host, %S session name, %Y year (4 digits), %M month, %D day, %h hour (24 h), %m minute, %s second, %% a '%'.
/// Unknown %x sequences are kept literally. Host and session text are reduced to file-name-safe characters
/// (letters, digits, '-', '_', '.', '@'; anything else becomes '_'), so the result never contains a path separator,
/// a drive colon or a reserved character, whatever the remote side or the session name contains.
[[nodiscard]] QString expandLogFileName(const QString& pattern, const QString& host, const QString& session, const QDateTime& when);

/// `directory/fileName`, or `directory/<base>-2.<ext>`, `-3`, ... if that file already exists (logs are never
/// overwritten by an automatic start).
[[nodiscard]] QString uniqueLogPath(const QString& directory, const QString& fileName);

}  // namespace st::terminal
