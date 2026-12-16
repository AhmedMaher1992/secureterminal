#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QWidget>
#include <functional>
#include <optional>

class QCheckBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QTextDocument;

namespace st::ui {

/// The text of a file and how it was written, so that saving changes nothing but the text.
struct ScratchpadText {
    QString text;  // line ends are '\n'
    bool bom = false;
    bool crlf = false;
};
inline constexpr qint64 kMaxScratchpadBytes = 5 * 1024 * 1024;
/// nullopt and `why`: not UTF-8, contains a NUL, or too large.
[[nodiscard]] std::optional<ScratchpadText> decodeScratchpad(const QByteArray& bytes, QString* why = nullptr);
[[nodiscard]] QByteArray encodeScratchpad(const ScratchpadText& text);

/// A pane with a plain text editor for notes (docs/workspace/scratchpad.md). It has no connection, is never a target of
/// broadcast, macros or buttons, and nothing of its text is stored or logged by the application: only the file the user
/// saves, and the path of that file.
class Scratchpad : public QWidget {
    Q_OBJECT
public:
    explicit Scratchpad(QWidget* parent = nullptr);

    [[nodiscard]] QPlainTextEdit* editor() const noexcept { return m_editor; }
    [[nodiscard]] QLineEdit* findEdit() const noexcept { return m_find; }
    [[nodiscard]] QLabel* findStatus() const noexcept { return m_findStatus; }
    [[nodiscard]] bool isFindOpen() const;
    /// Empty: never saved.
    [[nodiscard]] const QString& path() const noexcept { return m_path; }
    [[nodiscard]] bool isModified() const;
    /// The file's name or "Scratchpad", with a star while there are changes that were not saved.
    [[nodiscard]] QString title() const;

    /// Replaces the text. False and a message when the file cannot be read; the text stays then.
    bool openFile(const QString& path, QString* why = nullptr);
    /// Save and Save As. False: cancelled or failed (the user was told).
    bool save();
    bool saveAs();
    /// Save, discard or cancel when there are changes; true: it may be closed.
    bool confirmClose();

    /// The text as it would be saved now, also while it is locked and hidden (for the end of the Windows session only).
    [[nodiscard]] ScratchpadText unsavedText() const;
    /// Shows text that was recovered: it counts as changed. `path`: the file it belongs to, or empty.
    void restore(const QString& path, const ScratchpadText& text);

    void openFind();
    void closeFind();
    bool findNext(bool forward = true);

    /// docs/security/locking.md: nothing can be typed; with `hidden` the widget is also not shown, and its text is out of
    /// the reach of UI Automation.
    void setLocked(bool locked, bool hidden);

    // Tests answer these instead of a dialog.
    enum class Answer { Save, Discard, Cancel };
    std::function<Answer()> askUnsaved;
    std::function<QString(const QString& suggested)> askPath;
    std::function<bool()> askOverwriteChanged;  // the file was changed by another program
    std::function<void(const QString& problem)> tell;

signals:
    void titleChanged();
    void focused();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    bool writeTo(const QString& path);
    QPlainTextEdit* m_editor = nullptr;
    QWidget* m_findBar = nullptr;
    QLineEdit* m_find = nullptr;
    QCheckBox* m_findCase = nullptr;
    QLabel* m_findStatus = nullptr;
    QString m_path;
    bool m_bom = false;
    bool m_crlf = false;
    QDateTime m_fileTime;  // when the file had the text we know
    // The text with its undo history. While it is locked and hidden, the editor shows another, empty document instead.
    QTextDocument* m_text = nullptr;
    QTextDocument* m_curtain = nullptr;
    bool m_hidden = false;
    struct Place {
        int anchor = 0, position = 0, top = 0, left = 0;
    } m_place;
};

}  // namespace st::ui
