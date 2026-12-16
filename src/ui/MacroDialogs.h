#pragma once

#include <QDialog>
#include <optional>
#include <utility>
#include <vector>

#include "sessions/Model.h"
#include "workspace/WorkspaceModel.h"

class QCheckBox;
class QComboBox;
class QDialogButtonBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QListWidget;
class QPushButton;
class QRadioButton;
class QTableWidget;

namespace st::sessions {
class SessionManager;
}

namespace st::ui {

/// Edits a macro: name, description and its steps (one row per step: kind, text, regex, timeout, Enter). Also the
/// review of a recording, where `note` says what the recorder left out. Nothing is stored until Save, and saving goes
/// through SessionManager (validated there; a credential step can hold no text).
class MacroEditorDialog : public QDialog {
    Q_OBJECT
public:
    MacroEditorDialog(st::sessions::SessionManager& manager, st::sessions::Macro macro, const QString& note, QWidget* parent = nullptr);

    /// Validates and stores (create or update). False, with the problem shown, when it was refused.
    bool save();
    [[nodiscard]] const st::sessions::Macro& macro() const noexcept { return m_macro; }
    /// The macro as currently shown (not stored).
    [[nodiscard]] st::sessions::Macro edited() const;
    void setSteps(const std::vector<st::sessions::MacroStep>& steps);

    [[nodiscard]] QLineEdit* nameEdit() const noexcept { return m_name; }
    [[nodiscard]] QTableWidget* stepTable() const noexcept { return m_table; }
    [[nodiscard]] QLabel* noteLabel() const noexcept { return m_note; }
    /// Live problems of the steps as shown (for example a "Send saved password" step that follows no wait step).
    [[nodiscard]] QLabel* hintLabel() const noexcept { return m_hint; }
    /// Last refusal (tests read it instead of a message box).
    [[nodiscard]] const QString& lastError() const noexcept { return m_error; }
    void setQuiet(bool quiet) noexcept { m_quiet = quiet; }

private:
    void addRow(const st::sessions::MacroStep& step, int at = -1);
    void moveRow(int delta);
    void updateRow(int row);
    void updateHint();
    void fixTabOrder();

    st::sessions::SessionManager& m_manager;
    st::sessions::Macro m_macro;
    QLineEdit* m_name = nullptr;
    QLineEdit* m_description = nullptr;
    QTableWidget* m_table = nullptr;
    QLabel* m_note = nullptr;
    QLabel* m_hint = nullptr;
    QList<QPushButton*> m_rowButtons;
    QDialogButtonBox* m_box = nullptr;
    QString m_error;
    bool m_quiet = false;
};

/// Edits a button: label, scope (global, or only for one saved session) and what it does (run a macro or send text).
class ButtonEditorDialog : public QDialog {
    Q_OBJECT
public:
    /// `session`: the saved session the button may be limited to (id and name), if the active pane has one.
    ButtonEditorDialog(st::sessions::SessionManager& manager, st::sessions::MacroButton button,
                       std::optional<std::pair<std::string, QString>> session, QWidget* parent = nullptr);
    bool save();
    [[nodiscard]] const st::sessions::MacroButton& button() const noexcept { return m_button; }
    [[nodiscard]] QLineEdit* labelEdit() const noexcept { return m_label; }
    [[nodiscard]] QComboBox* scopeBox() const noexcept { return m_scope; }
    [[nodiscard]] QRadioButton* macroChoice() const noexcept { return m_runMacro; }
    [[nodiscard]] QComboBox* macroBox() const noexcept { return m_macroBox; }
    [[nodiscard]] QPlainTextEdit* textEdit() const noexcept { return m_text; }
    [[nodiscard]] QComboBox* folderBox() const noexcept { return m_folder; }
    [[nodiscard]] QComboBox* targetBox() const noexcept { return m_target; }
    [[nodiscard]] QCheckBox* enterBox() const noexcept { return m_enter; }
    [[nodiscard]] const QString& lastError() const noexcept { return m_error; }
    void setQuiet(bool quiet) noexcept { m_quiet = quiet; }

private:
    st::sessions::SessionManager& m_manager;
    st::sessions::MacroButton m_button;
    std::optional<std::pair<std::string, QString>> m_session;
    QLineEdit* m_label = nullptr;
    QComboBox* m_scope = nullptr;
    QRadioButton* m_runMacro = nullptr;
    QRadioButton* m_sendText = nullptr;
    QComboBox* m_macroBox = nullptr;
    QPlainTextEdit* m_text = nullptr;
    QComboBox* m_folder = nullptr;
    QComboBox* m_target = nullptr;
    QCheckBox* m_enter = nullptr;
    QString m_error;
    bool m_quiet = false;
};

/// The explicit choice of panes for running a macro or a button on more than the active pane, with the broadcast
/// warning. Only the active pane is checked at first, or `checked`; the default button is Cancel.
class TargetDialog : public QDialog {
    Q_OBJECT
public:
    TargetDialog(const QString& what, const std::vector<std::pair<st::workspace::PaneId, QString>>& panes,
                 std::optional<st::workspace::PaneId> active, QWidget* parent = nullptr, const std::vector<st::workspace::PaneId>& checked = {});
    [[nodiscard]] std::vector<st::workspace::PaneId> chosen() const;
    [[nodiscard]] QListWidget* list() const noexcept { return m_list; }
    [[nodiscard]] QLabel* warning() const noexcept { return m_warning; }
    [[nodiscard]] QPushButton* sendButton() const noexcept { return m_send; }

private:
    void update();
    QListWidget* m_list = nullptr;
    QLabel* m_warning = nullptr;
    QPushButton* m_send = nullptr;
    std::vector<st::workspace::PaneId> m_ids;
};

/// Lists macros and buttons with New / Edit / Delete (and Record, handled by the main window).
class MacroManagerDialog : public QDialog {
    Q_OBJECT
public:
    MacroManagerDialog(st::sessions::SessionManager& manager, std::optional<std::pair<std::string, QString>> session,
                       QWidget* parent = nullptr);
    [[nodiscard]] QListWidget* macroList() const noexcept { return m_macros; }
    [[nodiscard]] QListWidget* buttonList() const noexcept { return m_buttons; }
    void reload();

signals:
    void recordRequested();

private:
    void editMacro(bool create);
    void editButton(bool create);
    st::sessions::SessionManager& m_manager;
    std::optional<std::pair<std::string, QString>> m_session;
    QListWidget* m_macros = nullptr;
    QListWidget* m_buttons = nullptr;
};

}  // namespace st::ui
