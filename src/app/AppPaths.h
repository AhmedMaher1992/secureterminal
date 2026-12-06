#pragma once

#include <QString>

namespace st::app {

/// Resolved per-user directories. The root can be overridden with the
/// SECURETERMINAL_HOME environment variable (portable installs, tests);
/// otherwise the platform's standard locations are used.
struct AppPaths {
    QString configDir;  // settings.ini
    QString dataDir;    // database, known hosts
    QString logDir;     // application logs

    [[nodiscard]] static AppPaths resolve();
    [[nodiscard]] static AppPaths underRoot(const QString& root);

    /// Creates all directories. Returns false if any could not be created.
    [[nodiscard]] bool ensureExists() const;
    [[nodiscard]] QString settingsFile() const;
    [[nodiscard]] QString logFile() const;
};

}  // namespace st::app
