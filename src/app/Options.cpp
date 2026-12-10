#include "app/Options.h"

#include <QDir>
#include <QFileInfo>
#include <QStandardPaths>

namespace st::app {

namespace {
void checkFolder(QStringList& out, const QString& folder, const QString& what) {
    if (folder.isEmpty()) return;
    const QFileInfo info(folder);
    if (!QDir::isAbsolutePath(folder)) {
        out << QStringLiteral("The %1 must be a full path (for example C:\\Users\\you\\Downloads).").arg(what);
    } else if (!info.exists() || !info.isDir()) {
        out << QStringLiteral("The %1 \"%2\" does not exist.").arg(what, QDir::toNativeSeparators(folder));
    }
}
}  // namespace

QStringList validate(const UiOptions& options) {
    QStringList out;
    checkFolder(out, options.downloadFolder, QStringLiteral("download folder"));
    checkFolder(out, options.terminalLogFolder, QStringLiteral("terminal log folder"));
    if (options.logLevel < log::Level::Trace || options.logLevel > log::Level::Critical) {
        out << QStringLiteral("The application log level is not one of trace, debug, info, warning, error or critical.");
    }
    if (options.terminalPadding < 0 || options.terminalPadding > 32) {
        out << QStringLiteral("The terminal padding must be between 0 and 32 pixels.");
    }
    return out;
}

QString defaultTerminalLogFolder() {
    return QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) + QStringLiteral("/SecureTerminalLogs");
}

}  // namespace st::app
