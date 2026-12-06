#pragma once

#include <QByteArray>
#include <QSettings>
#include <QString>

#include "common/Logger.h"

namespace st::app {

/// Typed access to application settings stored in an INI file.
/// Must only be used from the GUI thread. Secrets are never stored here.
class Settings {
public:
    explicit Settings(const QString& iniPath);

    [[nodiscard]] log::Level logLevel() const;
    void setLogLevel(log::Level level);

    [[nodiscard]] QByteArray windowGeometry() const;
    void setWindowGeometry(const QByteArray& geometry);

    [[nodiscard]] QByteArray windowState() const;
    void setWindowState(const QByteArray& state);

    void sync() { m_settings.sync(); }
    [[nodiscard]] QSettings::Status status() const { return m_settings.status(); }

private:
    QSettings m_settings;
};

}  // namespace st::app
