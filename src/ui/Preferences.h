#pragma once

#include <QObject>
#include <QString>

namespace st::ui {

/// Process-wide user interface preferences that widgets deep in the workspace read when they act (Phase 11): the
/// multi-line paste confirmation of every terminal view and the folder file-transfer dialogs start in. MainWindow loads
/// them from app::Settings, applies changes from the Options dialog, and saves what a widget changes (for example
/// "Don't ask again" in the paste confirmation). Defaults: confirm, no download folder. GUI thread only.
class Preferences : public QObject {
    Q_OBJECT
public:
    static Preferences& instance();

    [[nodiscard]] bool confirmMultilinePaste() const noexcept { return m_confirmMultilinePaste; }
    void setConfirmMultilinePaste(bool on);
    /// Where X/Y/ZMODEM receive dialogs start (empty: the dialog's own default).
    [[nodiscard]] const QString& downloadFolder() const noexcept { return m_downloadFolder; }
    void setDownloadFolder(const QString& folder);
    /// Empty space between the terminal text and the pane's edges, in device-independent pixels (Phase 12; 0-32).
    [[nodiscard]] int terminalPadding() const noexcept { return m_terminalPadding; }
    void setTerminalPadding(int pixels);
    static constexpr int kDefaultTerminalPadding = 4;
    static constexpr int kMaxTerminalPadding = 32;

signals:
    void changed();

private:
    Preferences() = default;
    bool m_confirmMultilinePaste = true;
    QString m_downloadFolder;
    int m_terminalPadding = kDefaultTerminalPadding;
};

}  // namespace st::ui
