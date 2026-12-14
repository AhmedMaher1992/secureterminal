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
    if (options.theme != QLatin1String("system") && options.theme != QLatin1String("light") && options.theme != QLatin1String("dark")) {
        out << QStringLiteral("The theme must be one of: follow Windows, light, dark.");
    }
    if (options.idleMinutes < 0 || options.idleMinutes > 24 * 60) {
        out << QStringLiteral("The idle time of a tab must be between 0 and 1440 minutes.");
    }
    if (!options.remoteEditor.isEmpty()) {
        const QFileInfo editor(options.remoteEditor);
        if (!editor.isAbsolute() || !editor.isFile() || editor.suffix().compare(QStringLiteral("exe"), Qt::CaseInsensitive) != 0) {
            out << QStringLiteral("The editor for remote files must be the full path of an existing .exe program (or empty for the default text editor).");
        }
    }
    return out;
}

QString defaultTerminalLogFolder() {
    return QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) + QStringLiteral("/SecureTerminalLogs");
}

}  // namespace st::app
