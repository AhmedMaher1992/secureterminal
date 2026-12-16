#pragma once

#include <QString>
#include <QStringList>

#include "common/Logger.h"

namespace st::app {

/// Preferences kept in settings.ini that the Options dialog edits (Phase 11). Startup behaviour, the default shell and
/// the default profile live in the session database (sessions::ApplicationSettings) and are edited next to these.
/// Nothing here is a secret.
struct UiOptions {
    bool zmodemAutoDetect = true;     // offer a transfer when sz/rz start in a pane
    QString downloadFolder;           // where X/Y/ZMODEM receive dialogs start (empty: the dialog's default)
    bool buttonBarVisible = true;
    QString terminalLogFolder;        // default folder of manually started terminal logs (empty: Documents\SecureTerminalLogs)
    log::Level logLevel = log::Level::Info;  // application log
    bool confirmMultilinePaste = true;
    bool warnBeforeBroadcast = true;  // the warning before broadcast input is switched on
    int terminalPadding = 4;          // px between terminal text and the pane edges (Phase 12), 0-32
    QString theme = QStringLiteral("system");  // "system" (follow Windows), "light" or "dark" (Phase 15)
    int idleMinutes = 10;             // a connected tab without output for this long shows the idle mark; 0 = never
    bool connectBarVisible = true;    // the tool bar with one field to connect (Phase 15)
    bool rememberRecent = true;       // File > Recent Connections; off: nothing is recorded and the list is empty
    bool minimizeToTray = false;      // minimised windows go to the notification area
    bool closeToTray = false;         // closing the last window hides it there; Exit ends the application
    bool storeCommandHistory = false; // the command window's history is kept after exit, in a file only this user can open (Phase 16)
    QString remoteEditor;             // program for "Edit" in the SFTP browser (Phase 12); empty: the default text editor

    friend bool operator==(const UiOptions&, const UiOptions&) = default;
};

/// Problems with `options`, one sentence each; empty when they can be applied. Folders must be absolute paths of
/// existing directories (or empty).
[[nodiscard]] QStringList validate(const UiOptions& options);

/// The default folder for terminal logs when none is set.
[[nodiscard]] QString defaultTerminalLogFolder();

}  // namespace st::app
