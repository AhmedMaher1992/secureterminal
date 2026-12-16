#pragma once

#include <QByteArray>
#include <QMap>
#include <QSettings>
#include <QString>
#include <QStringList>
#include <optional>

#include "app/Options.h"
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

    /// Keyboard shortcut overrides: stable action key -> portable key text (see st::ui::ShortcutMap::overrides()).
    /// Only actions that differ from their defaults are stored; an empty value means "explicitly unbound".
    [[nodiscard]] QMap<QString, QString> shortcutOverrides() const;
    void setShortcutOverrides(const QMap<QString, QString>& overrides);

    /// The preferences the Options dialog edits (Phase 11; before, some of them went to the Windows registry).
    [[nodiscard]] UiOptions uiOptions() const;
    void setUiOptions(const UiOptions& options);
    void setButtonBarVisible(bool visible);
    void setZmodemAutoDetect(bool on);
    void setConfirmMultilinePaste(bool on);
    void setWarnBeforeBroadcast(bool on);
    void setConnectBarVisible(bool visible);
    void setStoreCommandHistory(bool on);
    /// Folders of commands a new window shows as button bars (nullopt: never chosen).
    [[nodiscard]] std::optional<QStringList> buttonBars() const;
    void setButtonBars(const QStringList& folders);
    /// When the recent list was cleared (ms since the epoch): older uses of saved sessions are not listed.
    [[nodiscard]] qint64 recentClearedAt() const;
    void setRecentClearedAt(qint64 when);
    void setTerminalLogFolder(const QString& folder);
    /// The newest crash record the user was told about (file name, Phase 12); a newer one is reported at start.
    [[nodiscard]] QString lastCrashRecordSeen() const;
    void setLastCrashRecordSeen(const QString& name);

    void sync() { m_settings.sync(); }
    [[nodiscard]] QSettings::Status status() const { return m_settings.status(); }

private:
    QSettings m_settings;
};

}  // namespace st::app
