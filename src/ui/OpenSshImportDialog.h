#pragma once

#include <QDialog>
#include <string>

#include "sessions/SshImport.h"
#include "sshimport/OpenSshConfig.h"

class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTableWidget;

namespace st::sessions {
class SessionManager;
}

namespace st::ui {

/// File > Import > OpenSSH Configuration: parse a config file (read-only, nothing is executed), show what was found,
/// let the user choose hosts and a conflict policy, then import into the application's own session database.
class OpenSshImportDialog final : public QDialog {
    Q_OBJECT
public:
    OpenSshImportDialog(st::sessions::SessionManager& manager, const QString& initialPath, QWidget* parent = nullptr);

    /// Parses `path` (and its Includes) and fills the list. Returns false when the file cannot be read.
    bool loadFile(const QString& path);
    [[nodiscard]] int candidateCount() const;
    void setChecked(int row, bool checked);
    void setConflictPolicy(st::sessions::ImportConflict policy);
    /// Imports the checked hosts; the summary is also shown in the dialog.
    st::sessions::ImportSummary importChecked();
    [[nodiscard]] QString detailsText() const;
    [[nodiscard]] const st::sshimport::ImportResult& result() const noexcept { return m_result; }
    /// Test hook: no message boxes are shown when set.
    void setSilent(bool silent) noexcept { m_silent = silent; }

private:
    void browse();
    void showDetails();

    st::sessions::SessionManager& m_manager;
    st::sshimport::ImportResult m_result;
    QLineEdit* m_path = nullptr;
    QTableWidget* m_table = nullptr;
    QPlainTextEdit* m_details = nullptr;
    QComboBox* m_conflict = nullptr;
    QPushButton* m_import = nullptr;
    QLabel* m_summary = nullptr;
    bool m_silent = false;
};

}  // namespace st::ui
