#pragma once

#include <QDialog>
#include <array>

#include "sessions/Model.h"

class QCheckBox;
class QTableWidget;
class QComboBox;
class QDoubleSpinBox;
class QFontComboBox;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSpinBox;
class QWidget;

namespace st::sessions {
class SessionManager;
}

namespace st::ui {

/// Manages terminal profiles and the default profile: appearance (font, colours incl. a custom palette, cursor),
/// behaviour (scrollback, copy-on-select, bell, terminal type) and logging defaults (automatic start, format,
/// timestamps, folder, file name template). Only settings the terminal really honours are offered.
class ProfilesDialog : public QDialog {
    Q_OBJECT
public:
    explicit ProfilesDialog(st::sessions::SessionManager& manager, QWidget* parent = nullptr);

    /// The profile as currently edited (not yet saved); used by tests.
    [[nodiscard]] st::sessions::TerminalProfile editedProfile() const;
    void selectProfile(const st::sessions::Id& id) { reload(id); }
    bool save() { return saveCurrent(); }
    [[nodiscard]] QTableWidget* highlightTable() const noexcept { return m_highlights; }
    [[nodiscard]] QCheckBox* linksCheck() const noexcept { return m_links; }
    /// Adds a highlighting row (tests and the Add button).
    void addHighlightRow(const st::sessions::HighlightRule& rule);

private:
    void reload(const st::sessions::Id& select = {});
    void showProfile(const st::sessions::Id& id);
    bool saveCurrent();
    void addProfile();
    void deleteCurrent();
    void makeDefault();
    void report(const std::string& message);
    void onSchemeChanged();
    void onAutoLogToggled(bool on);
    void refreshCustomButtons();

    st::sessions::SessionManager& m_manager;
    st::sessions::Id m_current;
    st::sessions::Id m_default;
    st::sessions::TerminalProfile m_loaded;  // the saved state of m_current (keeps fields this dialog does not show)
    QListWidget* m_list = nullptr;
    QLineEdit* m_name = nullptr;
    QFontComboBox* m_font = nullptr;
    QCheckBox* m_useDefaultFont = nullptr;
    QDoubleSpinBox* m_size = nullptr;
    QSpinBox* m_scrollback = nullptr;
    QCheckBox* m_copyOnSelect = nullptr;
    QComboBox* m_scheme = nullptr;
    QWidget* m_customBox = nullptr;
    std::array<QPushButton*, st::sessions::kCustomPaletteSize> m_customButtons{};
    st::sessions::CustomPalette m_custom{};
    QComboBox* m_cursorShape = nullptr;
    QCheckBox* m_cursorBlink = nullptr;
    QComboBox* m_bell = nullptr;
    QComboBox* m_terminalType = nullptr;
    QCheckBox* m_logAuto = nullptr;
    QComboBox* m_logFormat = nullptr;
    QCheckBox* m_logTimestamps = nullptr;
    QTableWidget* m_highlights = nullptr;
    QCheckBox* m_links = nullptr;
    QLineEdit* m_logDirectory = nullptr;
    QLineEdit* m_logTemplate = nullptr;
    QPushButton* m_save = nullptr;
    QPushButton* m_delete = nullptr;
    QPushButton* m_makeDefault = nullptr;
    bool m_loading = false;
};

}  // namespace st::ui
