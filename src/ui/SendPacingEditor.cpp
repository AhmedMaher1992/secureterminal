#include "ui/SendPacingEditor.h"

#include <QCheckBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QSpinBox>

namespace st::ui {

using st::sessions::SendPacing;

SendPacingEditor::SendPacingEditor(QWidget* parent) : QWidget(parent) {
    auto* form = new QFormLayout(this);
    form->setContentsMargins(0, 0, 0, 0);
    const auto spin = [this](int low, int high, const QString& suffix, const QString& name) {
        auto* box = new QSpinBox(this);
        box->setRange(low, high);
        box->setSuffix(suffix);
        box->setAccessibleName(name);
        connect(box, &QSpinBox::valueChanged, this, &SendPacingEditor::changed);
        return box;
    };
    m_character = spin(0, SendPacing::kMaxCharDelayMs, tr(" ms"), tr("Delay after each character"));
    m_character->setSpecialValueText(tr("none"));
    m_line = spin(0, SendPacing::kMaxLineDelayMs, tr(" ms"), tr("Delay after each line"));
    m_line->setSpecialValueText(tr("none"));
    m_line->setSingleStep(50);
    m_prompt = new QLineEdit(this);
    m_prompt->setMaxLength(255);
    m_prompt->setPlaceholderText(tr("empty = do not wait, for example: router#"));
    m_prompt->setAccessibleName(tr("Prompt to wait for before the next line"));
    m_regex = new QCheckBox(tr("Regular expression"), this);
    m_timeout = spin(1, SendPacing::kMaxPromptTimeoutMs / 1000, tr(" s"), tr("How long to wait for the prompt"));
    connect(m_prompt, &QLineEdit::textChanged, this, [this] {
        refresh();
        emit changed();
    });
    connect(m_regex, &QCheckBox::toggled, this, &SendPacingEditor::changed);
    form->addRow(tr("Delay per character"), m_character);
    form->addRow(tr("Delay per line"), m_line);
    form->addRow(tr("Wait before the next line for"), m_prompt);
    auto* how = new QHBoxLayout;
    how->addWidget(m_regex);
    how->addWidget(m_timeout);
    how->addStretch(1);
    form->addRow(tr("Prompt"), how);
    setPacing({});
}

void SendPacingEditor::refresh() {
    const bool waits = !m_prompt->text().isEmpty();
    m_regex->setEnabled(waits);
    m_timeout->setEnabled(waits);
}

void SendPacingEditor::setPacing(const SendPacing& p) {
    m_character->setValue(p.charDelayMs);
    m_line->setValue(p.lineDelayMs);
    m_prompt->setText(QString::fromStdString(p.prompt));
    m_regex->setChecked(p.promptRegex);
    m_timeout->setValue(std::max(1, p.promptTimeoutMs / 1000));
    refresh();
}

SendPacing SendPacingEditor::pacing() const {
    SendPacing p;
    p.charDelayMs = m_character->value();
    p.lineDelayMs = m_line->value();
    p.prompt = m_prompt->text().toStdString();
    p.promptRegex = !p.prompt.empty() && m_regex->isChecked();
    p.promptTimeoutMs = p.prompt.empty() ? SendPacing{}.promptTimeoutMs : m_timeout->value() * 1000;
    return p;
}

}  // namespace st::ui
