#pragma once

#include <QDialog>
#include <optional>

#include "app/Options.h"
#include "sessions/Model.h"

class QCheckBox;
class QComboBox;
class QDialogButtonBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QSpinBox;

namespace st::sessions {
class SessionManager;
}

namespace st::ui {

/// Tools > Options (Phase 11): one place for the settings that were spread over menus and settings.ini. Startup
/// behaviour, default shell and default profile are stored in the session database; the rest in settings.ini.
/// Values are validated before OK or Apply are enabled; Apply and OK store them and emit applied(), which MainWindow
/// uses to apply them at once (nothing needs a restart). "Restore Defaults" fills in the defaults (applied on OK/Apply).
class OptionsDialog : public QDialog {
    Q_OBJECT
public:
    struct Values {
        app::UiOptions ui;
        // Session database (absent without a session manager).
        std::optional<sessions::ApplicationSettings> app;
        friend bool operator==(const Values&, const Values&) = default;
    };

    /// `manager` may be null (no session database): the startup, shell and profile fields are then disabled.
    OptionsDialog(const app::UiOptions& current, sessions::SessionManager* manager, QWidget* parent = nullptr);

    [[nodiscard]] Values values() const;
    void setValues(const Values& values);
    /// The defaults (settings.ini defaults and the database defaults: local shell at startup, default shell, Default
    /// profile).
    [[nodiscard]] static Values defaults();
    /// Problems with what is shown (empty: OK and Apply are enabled).
    [[nodiscard]] QStringList problems() const;
    /// Stores what is shown; false (with problems() or the database error in errorText()) when it was refused.
    bool apply();
    [[nodiscard]] const QString& errorText() const noexcept { return m_error; }

    // For tests.
    [[nodiscard]] QComboBox* startupBox() const noexcept { return m_startup; }
    [[nodiscard]] QComboBox* shellBox() const noexcept { return m_shell; }
    [[nodiscard]] QComboBox* profileBox() const noexcept { return m_profile; }
    [[nodiscard]] QCheckBox* zmodemCheck() const noexcept { return m_zmodem; }
    [[nodiscard]] QLineEdit* downloadEdit() const noexcept { return m_download; }
    [[nodiscard]] QCheckBox* buttonBarCheck() const noexcept { return m_buttonBar; }
    [[nodiscard]] QSpinBox* paddingSpin() const noexcept { return m_padding; }
    [[nodiscard]] QLineEdit* logFolderEdit() const noexcept { return m_logFolder; }
    [[nodiscard]] QLineEdit* editorEdit() const noexcept { return m_editor; }
    [[nodiscard]] QComboBox* logLevelBox() const noexcept { return m_logLevel; }
    [[nodiscard]] QCheckBox* pasteCheck() const noexcept { return m_paste; }
    [[nodiscard]] QCheckBox* broadcastCheck() const noexcept { return m_broadcast; }
    [[nodiscard]] QComboBox* themeBox() const noexcept { return m_theme; }
    [[nodiscard]] QSpinBox* idleSpin() const noexcept { return m_idle; }
    [[nodiscard]] QCheckBox* connectBarCheck() const noexcept { return m_connectBar; }
    [[nodiscard]] QCheckBox* recentCheck() const noexcept { return m_recent; }
    [[nodiscard]] QCheckBox* trayMinimizeCheck() const noexcept { return m_trayMinimize; }
    [[nodiscard]] QCheckBox* trayCloseCheck() const noexcept { return m_trayClose; }
    [[nodiscard]] QDialogButtonBox* buttons() const noexcept { return m_buttons; }
    [[nodiscard]] QLabel* problemLabel() const noexcept { return m_problems; }

signals:
    /// The values were stored; apply them to the running application.
    void applied(const st::ui::OptionsDialog::Values& values);

private:
    void revalidate();

    sessions::SessionManager* m_manager = nullptr;
    sessions::ApplicationSettings m_loadedApp;
    QComboBox* m_startup = nullptr;
    QComboBox* m_shell = nullptr;
    QComboBox* m_profile = nullptr;
    QCheckBox* m_zmodem = nullptr;
    QLineEdit* m_download = nullptr;
    QCheckBox* m_buttonBar = nullptr;
    QSpinBox* m_padding = nullptr;
    QComboBox* m_theme = nullptr;
    QSpinBox* m_idle = nullptr;
    QCheckBox* m_connectBar = nullptr;
    QCheckBox* m_recent = nullptr;
    QCheckBox* m_trayMinimize = nullptr;
    QCheckBox* m_trayClose = nullptr;
    QLineEdit* m_logFolder = nullptr;
    QLineEdit* m_editor = nullptr;
    QComboBox* m_logLevel = nullptr;
    QCheckBox* m_paste = nullptr;
    QCheckBox* m_broadcast = nullptr;
    QLabel* m_problems = nullptr;
    QDialogButtonBox* m_buttons = nullptr;
    QString m_error;
};

}  // namespace st::ui
