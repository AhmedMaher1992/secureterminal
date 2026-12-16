#include "app/Settings.h"

namespace st::app {

namespace {
constexpr auto kLogLevel = "logging/level";
constexpr auto kGeometry = "window/geometry";
constexpr auto kState = "window/state";
constexpr auto kShortcutGroup = "shortcuts";
constexpr auto kZmodem = "transfers/zmodemAutoDetect";
constexpr auto kDownload = "transfers/downloadFolder";
constexpr auto kButtonBar = "buttonBar/visible";
constexpr auto kLogFolder = "logging/directory";
constexpr auto kPaste = "confirmations/multilinePaste";
constexpr auto kBroadcast = "confirmations/broadcastWarning";
constexpr auto kPadding = "terminal/padding";
constexpr auto kRemoteEditor = "sftp/editor";
constexpr auto kTheme = "window/theme";
constexpr auto kConnectBar = "connectBar/visible";
constexpr auto kRecent = "recent/enabled";
constexpr auto kRecentCleared = "recent/clearedAt";
constexpr auto kTrayMinimize = "window/minimizeToTray";
constexpr auto kTrayClose = "window/closeToTray";
constexpr auto kStoreCommands = "ui/storeCommandHistory";
constexpr auto kButtonBars = "ui/buttonBars";
constexpr auto kIdleMinutes = "tabs/idleMinutes";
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

UiOptions Settings::uiOptions() const {
    UiOptions o;
    o.zmodemAutoDetect = m_settings.value(kZmodem, o.zmodemAutoDetect).toBool();
    o.downloadFolder = m_settings.value(kDownload).toString();
    o.buttonBarVisible = m_settings.value(kButtonBar, o.buttonBarVisible).toBool();
    o.terminalLogFolder = m_settings.value(kLogFolder).toString();
    o.logLevel = logLevel();
    o.confirmMultilinePaste = m_settings.value(kPaste, o.confirmMultilinePaste).toBool();
    o.warnBeforeBroadcast = m_settings.value(kBroadcast, o.warnBeforeBroadcast).toBool();
    bool ok = false;
    const int padding = m_settings.value(kPadding, o.terminalPadding).toInt(&ok);
    if (ok && padding >= 0 && padding <= 32) o.terminalPadding = padding;  // a hand-edited value out of range keeps the default
    o.remoteEditor = m_settings.value(kRemoteEditor).toString();
    if (const QString theme = m_settings.value(kTheme).toString(); theme == QLatin1String("light") || theme == QLatin1String("dark")) o.theme = theme;
    o.connectBarVisible = m_settings.value(kConnectBar, o.connectBarVisible).toBool();
    o.rememberRecent = m_settings.value(kRecent, o.rememberRecent).toBool();
    o.minimizeToTray = m_settings.value(kTrayMinimize, o.minimizeToTray).toBool();
    o.closeToTray = m_settings.value(kTrayClose, o.closeToTray).toBool();
    o.storeCommandHistory = m_settings.value(kStoreCommands, o.storeCommandHistory).toBool();
    const int idle = m_settings.value(kIdleMinutes, o.idleMinutes).toInt(&ok);
    if (ok && idle >= 0 && idle <= 24 * 60) o.idleMinutes = idle;
    return o;
}

void Settings::setUiOptions(const UiOptions& o) {
    m_settings.setValue(kZmodem, o.zmodemAutoDetect);
    m_settings.setValue(kDownload, o.downloadFolder);
    m_settings.setValue(kButtonBar, o.buttonBarVisible);
    m_settings.setValue(kLogFolder, o.terminalLogFolder);
    setLogLevel(o.logLevel);
    m_settings.setValue(kPaste, o.confirmMultilinePaste);
    m_settings.setValue(kBroadcast, o.warnBeforeBroadcast);
    m_settings.setValue(kPadding, o.terminalPadding);
    m_settings.setValue(kRemoteEditor, o.remoteEditor);
    m_settings.setValue(kTheme, o.theme);
    m_settings.setValue(kConnectBar, o.connectBarVisible);
    m_settings.setValue(kRecent, o.rememberRecent);
    m_settings.setValue(kTrayMinimize, o.minimizeToTray);
    m_settings.setValue(kTrayClose, o.closeToTray);
    m_settings.setValue(kStoreCommands, o.storeCommandHistory);
    m_settings.setValue(kIdleMinutes, o.idleMinutes);
}

void Settings::setButtonBarVisible(bool visible) { m_settings.setValue(kButtonBar, visible); }
void Settings::setStoreCommandHistory(bool on) { m_settings.setValue(kStoreCommands, on); }
std::optional<QStringList> Settings::buttonBars() const {
    return m_settings.contains(kButtonBars) ? std::optional(m_settings.value(kButtonBars).toStringList()) : std::nullopt;
}
void Settings::setButtonBars(const QStringList& folders) { m_settings.setValue(kButtonBars, folders); }
void Settings::setConnectBarVisible(bool visible) { m_settings.setValue(kConnectBar, visible); }
qint64 Settings::recentClearedAt() const { return m_settings.value(kRecentCleared, 0).toLongLong(); }
void Settings::setRecentClearedAt(qint64 when) { m_settings.setValue(kRecentCleared, when); }
void Settings::setZmodemAutoDetect(bool on) { m_settings.setValue(kZmodem, on); }
void Settings::setConfirmMultilinePaste(bool on) { m_settings.setValue(kPaste, on); }
void Settings::setWarnBeforeBroadcast(bool on) { m_settings.setValue(kBroadcast, on); }
void Settings::setTerminalLogFolder(const QString& folder) { m_settings.setValue(kLogFolder, folder); }
QString Settings::lastCrashRecordSeen() const { return m_settings.value(QStringLiteral("diagnostics/lastCrashRecord")).toString(); }
void Settings::setLastCrashRecordSeen(const QString& name) { m_settings.setValue(QStringLiteral("diagnostics/lastCrashRecord"), name); }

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
