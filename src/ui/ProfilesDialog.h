#pragma once

#include <QDialog>

#include "sessions/Model.h"

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFontComboBox;
class QLineEdit;
class QListWidget;
class QPushButton;
class QSpinBox;

namespace st::sessions {
class SessionManager;
}

namespace st::ui {

/// Manages terminal profiles (font, size, colour scheme, scrollback, copy-on-select) and the default profile.
class ProfilesDialog : public QDialog {
    Q_OBJECT
public:
    explicit ProfilesDialog(st::sessions::SessionManager& manager, QWidget* parent = nullptr);

private:
    void reload(const st::sessions::Id& select = {});
    void showProfile(const st::sessions::Id& id);
    void saveCurrent();
    void addProfile();
    void deleteCurrent();
    void makeDefault();
    void report(const std::string& message);

    st::sessions::SessionManager& m_manager;
    st::sessions::Id m_current;
    st::sessions::Id m_default;
    QListWidget* m_list = nullptr;
    QLineEdit* m_name = nullptr;
    QFontComboBox* m_font = nullptr;
    QCheckBox* m_useDefaultFont = nullptr;
    QDoubleSpinBox* m_size = nullptr;
    QSpinBox* m_scrollback = nullptr;
    QCheckBox* m_copyOnSelect = nullptr;
    QComboBox* m_scheme = nullptr;
    QPushButton* m_save = nullptr;
    QPushButton* m_delete = nullptr;
    QPushButton* m_makeDefault = nullptr;
};

}  // namespace st::ui
