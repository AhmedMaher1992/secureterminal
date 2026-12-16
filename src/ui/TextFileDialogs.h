#pragma once

#include <QDialog>

#include "sessions/Model.h"
#include "ui/TextFileIo.h"

class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;

namespace st::ui {

class SendPacingEditor;

/// How a file is sent (docs/terminal/text-files.md).
struct FileSendOptions {
    bool binary = false;
    FileLineEnd lineEnd = FileLineEnd::Enter;
    st::sessions::SendPacing pacing;
};

/// Shows what is about to be typed into a session: the size and the first lines, read on another thread.
class SendFileDialog final : public QDialog {
    Q_OBJECT
public:
    SendFileDialog(const QString& path, const QString& session, const FileSendOptions& start, QWidget* parent = nullptr);
    [[nodiscard]] FileSendOptions options() const;
    [[nodiscard]] QPushButton* sendButton() const noexcept { return m_send; }
    [[nodiscard]] QLabel* size() const noexcept { return m_size; }
    [[nodiscard]] QLabel* advice() const noexcept { return m_advice; }
    [[nodiscard]] QPlainTextEdit* preview() const noexcept { return m_preview; }
    [[nodiscard]] QComboBox* lineEnd() const noexcept { return m_lineEnd; }
    [[nodiscard]] SendPacingEditor* pacing() const noexcept { return m_pacing; }

private:
    void showPreview(const FileSource::Preview& preview);
    bool m_binary;
    QLabel* m_size = nullptr;
    QLabel* m_advice = nullptr;
    QPlainTextEdit* m_preview = nullptr;
    QComboBox* m_lineEnd = nullptr;
    SendPacingEditor* m_pacing = nullptr;
    QPushButton* m_send = nullptr;
};

/// Where the output of a session goes, and how it is written.
class ReceiveFileDialog final : public QDialog {
    Q_OBJECT
public:
    ReceiveFileDialog(const QString& path, const QString& session, QWidget* parent = nullptr);
    [[nodiscard]] QString path() const;
    [[nodiscard]] bool plainText() const;
    [[nodiscard]] QLineEdit* pathEdit() const noexcept { return m_path; }
    [[nodiscard]] QComboBox* format() const noexcept { return m_format; }
    [[nodiscard]] QPushButton* receiveButton() const noexcept { return m_receive; }
    void accept() override;  // asks before a file is replaced

private:
    QLineEdit* m_path = nullptr;
    QComboBox* m_format = nullptr;
    QPushButton* m_receive = nullptr;
};

}  // namespace st::ui
