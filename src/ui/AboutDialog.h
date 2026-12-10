#pragma once

#include <QDialog>
#include <QString>
#include <utility>
#include <vector>

class QLabel;
class QPushButton;

namespace st::ui {

/// Help > About SecureTerminal (Phase 11): version, build, the versions of Qt, libssh, mbedTLS and SQLite in use, and
/// the data, settings and log folders. "Copy" puts the same text on the clipboard (for bug reports: it contains no
/// secrets, only versions and folder paths). "Third-Party Notices" shows THIRD-PARTY-NOTICES.txt from the installation
/// folder.
class AboutDialog : public QDialog {
    Q_OBJECT
public:
    explicit AboutDialog(QWidget* parent = nullptr);

    /// Name/value rows as shown (tests, Copy).
    [[nodiscard]] static std::vector<std::pair<QString, QString>> facts();
    [[nodiscard]] static QString factsText();
    /// THIRD-PARTY-NOTICES.txt next to the executable (installed, and copied there in the build tree); empty if absent.
    [[nodiscard]] static QString noticesPath();

    [[nodiscard]] QPushButton* noticesButton() const noexcept { return m_notices; }

private:
    int m_widestValue = 0;
    QPushButton* m_notices = nullptr;
};

}  // namespace st::ui
