#pragma once

#include <QByteArray>
#include <QDialog>
#include <optional>
#include <string>
#include <vector>

#include "sessions/Model.h"
#include "sessions/Portability.h"
#include "textimport/DelimitedText.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;

namespace st::ui {

/// The bytes of a text file as UTF-8: UTF-8 (with or without a mark), UTF-16 with a mark, else the Windows code page.
/// `note` says so when it was the code page.
[[nodiscard]] std::string textFileToUtf8(const QByteArray& bytes, QString* note = nullptr);

/// Sessions > Import > Delimited Text (CSV)...: what the columns of the file are (docs/sessions/session-manager.md). The
/// preview and the conflict choices come afterwards, in the dialog every session import uses. Columns that hold passwords
/// were emptied while the file was parsed; they cannot be chosen here.
class DelimitedImportDialog : public QDialog {
    Q_OBJECT
public:
    DelimitedImportDialog(const QString& fileName, const QByteArray& bytes, st::sessions::SavedSession defaults, QWidget* parent = nullptr);
    ~DelimitedImportDialog() override;

    [[nodiscard]] QComboBox* delimiterBox() const noexcept { return m_delimiter; }
    [[nodiscard]] QCheckBox* headerCheck() const noexcept { return m_header; }
    [[nodiscard]] QLineEdit* userEdit() const noexcept { return m_user; }
    [[nodiscard]] QTableWidget* columns() const noexcept { return m_columns; }
    /// What column `column` is used for; nullptr for a column that is never imported.
    [[nodiscard]] QComboBox* useBox(int column) const;
    [[nodiscard]] QLabel* summary() const noexcept { return m_summary; }
    [[nodiscard]] QLabel* problem() const noexcept { return m_problem; }
    [[nodiscard]] QPushButton* nextButton() const noexcept { return m_next; }
    [[nodiscard]] st::sessions::ImportBundle bundle() const;

private:
    void parse(bool guessHeader);
    void refresh();
    [[nodiscard]] std::vector<st::textimport::Field> mapping() const;

    std::string m_text;
    QString m_note;
    st::sessions::SavedSession m_defaults;
    std::optional<st::textimport::Table> m_table;
    QComboBox* m_delimiter = nullptr;
    QCheckBox* m_header = nullptr;
    QLineEdit* m_user = nullptr;
    QTableWidget* m_columns = nullptr;
    QLabel* m_summary = nullptr;
    QLabel* m_problem = nullptr;
    QPushButton* m_next = nullptr;
    QPushButton* m_cancel = nullptr;
};

}  // namespace st::ui
