#include "app/AppPaths.h"

#include <QDir>
#include <QStandardPaths>

namespace st::app {

AppPaths AppPaths::underRoot(const QString& root) {
    const QDir dir(root);
    return {dir.filePath(QStringLiteral("config")), dir.filePath(QStringLiteral("data")),
            dir.filePath(QStringLiteral("logs"))};
}

AppPaths AppPaths::resolve() {
    const QString home = qEnvironmentVariable("SECURETERMINAL_HOME");
    if (!home.isEmpty()) {
        return underRoot(QDir::cleanPath(home));
    }
    return {QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation),
            QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation),
            QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation))
                .filePath(QStringLiteral("logs"))};
}

bool AppPaths::ensureExists() const {
    bool ok = true;
    for (const QString& path : {configDir, dataDir, logDir}) {
        ok = QDir().mkpath(path) && ok;
    }
    return ok;
}

QString AppPaths::settingsFile() const {
    return QDir(configDir).filePath(QStringLiteral("settings.ini"));
}

QString AppPaths::logFile() const {
    return QDir(logDir).filePath(QStringLiteral("securet.log"));
}

}  // namespace st::app
