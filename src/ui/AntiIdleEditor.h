#pragma once

#include <QWidget>

#include "sessions/Model.h"

class QCheckBox;
class QLabel;
class QLineEdit;
class QSpinBox;

namespace st::ui {

/// "When nothing was sent for N seconds, send ..." (docs/terminal/anti-idle.md), for the session editor and *Edit Several Sessions*.
class AntiIdleEditor final : public QWidget {
    Q_OBJECT
public:
    explicit AntiIdleEditor(QWidget* parent = nullptr);
    void setValue(const st::sessions::AntiIdle& value);
    [[nodiscard]] st::sessions::AntiIdle value() const;
    [[nodiscard]] QCheckBox* enabledBox() const noexcept { return m_on; }
    [[nodiscard]] QSpinBox* seconds() const noexcept { return m_seconds; }
    [[nodiscard]] QLineEdit* text() const noexcept { return m_text; }
    [[nodiscard]] QLabel* problem() const noexcept { return m_problem; }

signals:
    void changed();

private:
    void refresh();
    QCheckBox* m_on = nullptr;
    QSpinBox* m_seconds = nullptr;
    QLineEdit* m_text = nullptr;
    QLabel* m_problem = nullptr;
};

}  // namespace st::ui
