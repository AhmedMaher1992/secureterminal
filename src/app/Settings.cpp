#include "app/Settings.h"

namespace st::app {

namespace {
constexpr auto kLogLevel = "logging/level";
constexpr auto kGeometry = "window/geometry";
constexpr auto kState = "window/state";
constexpr auto kShortcutGroup = "shortcuts";
}  // namespace

Settings::Settings(const QString& iniPath) : m_settings(iniPath, QSettings::IniFormat) {}

log::Level Settings::logLevel() const {
    const QString text = m_settings.value(kLogLevel, QStringLiteral("info")).toString();
    return log::parseLevel(text.toStdString()).value_or(log::Level::Info);
}

void Settings::setLogLevel(log::Level level) {
    const auto name = log::toString(level);
    m_settings.setValue(kLogLevel, QString::fromUtf8(name.data(), static_cast<qsizetype>(name.size())));
}

QByteArray Settings::windowGeometry() const { return m_settings.value(kGeometry).toByteArray(); }

void Settings::setWindowGeometry(const QByteArray& geometry) {
    m_settings.setValue(kGeometry, geometry);
}

QByteArray Settings::windowState() const { return m_settings.value(kState).toByteArray(); }

void Settings::setWindowState(const QByteArray& state) { m_settings.setValue(kState, state); }

QMap<QString, QString> Settings::shortcutOverrides() const {
    QMap<QString, QString> out;
    QSettings& s = const_cast<QSettings&>(m_settings);  // group navigation only; no write
    s.beginGroup(kShortcutGroup);
    for (const QString& key : s.childKeys()) {
        out.insert(key, s.value(key).toString());
    }
    s.endGroup();
    return out;
}

void Settings::setShortcutOverrides(const QMap<QString, QString>& overrides) {
    m_settings.remove(kShortcutGroup);
    m_settings.beginGroup(kShortcutGroup);
    for (auto it = overrides.cbegin(); it != overrides.cend(); ++it) {
        m_settings.setValue(it.key(), it.value());
    }
    m_settings.endGroup();
}

}  // namespace st::app
