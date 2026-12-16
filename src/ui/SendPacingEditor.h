#pragma once

#include <QWidget>

#include "sessions/Model.h"

class QCheckBox;
class QLabel;
class QLineEdit;
class QSpinBox;

namespace st::ui {

/// Delay per character, delay per line, and a prompt to wait for before the next line (docs/terminal/send-queue.md). Used by
/// the session editor, by *Edit Several Sessions* and wherever a text is sent with other values than the session's.
class SendPacingEditor final : public QWidget {
    Q_OBJECT
public:
    explicit SendPacingEditor(QWidget* parent = nullptr);
    void setPacing(const st::sessions::SendPacing& pacing);
    [[nodiscard]] st::sessions::SendPacing pacing() const;

    [[nodiscard]] QSpinBox* characterDelay() const noexcept { return m_character; }
    [[nodiscard]] QSpinBox* lineDelay() const noexcept { return m_line; }
    [[nodiscard]] QLineEdit* prompt() const noexcept { return m_prompt; }
    [[nodiscard]] QCheckBox* regex() const noexcept { return m_regex; }
    [[nodiscard]] QSpinBox* timeout() const noexcept { return m_timeout; }

signals:
    void changed();

private:
    void refresh();
    QSpinBox* m_character = nullptr;
    QSpinBox* m_line = nullptr;
    QLineEdit* m_prompt = nullptr;
    QCheckBox* m_regex = nullptr;
    QSpinBox* m_timeout = nullptr;
};

}  // namespace st::ui
