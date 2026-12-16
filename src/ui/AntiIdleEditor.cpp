#include "ui/AntiIdleEditor.h"

#include <QCheckBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QSpinBox>

#include "sessions/Escapes.h"

namespace st::ui {

using st::sessions::AntiIdle;

AntiIdleEditor::AntiIdleEditor(QWidget* parent) : QWidget(parent) {
    auto* form = new QFormLayout(this);
    form->setContentsMargins(0, 0, 0, 0);
    m_on = new QCheckBox(tr("Send a text when nothing was sent for a while"), this);
    form->addRow(m_on);
    m_seconds = new QSpinBox(this);
    m_seconds->setRange(AntiIdle::kMinSeconds, AntiIdle::kMaxSeconds);
    m_seconds->setSuffix(tr(" s"));
    m_seconds->setAccessibleName(tr("Seconds without input"));
    form->addRow(tr("After"), m_seconds);
    m_text = new QLineEdit(this);
    m_text->setMaxLength(static_cast<int>(AntiIdle::kMaxTextBytes));
    m_text->setAccessibleName(tr("Text to send against being logged out"));
    m_text->setToolTip(tr("Escapes: \\r Enter, \\n line feed, \\t Tab, \\b Backspace, \\e Escape, \\\\ backslash, \\xHH, \\uHHHH"));
    form->addRow(tr("Text"), m_text);
    m_problem = new QLabel(this);
    m_problem->setWordWrap(true);
    form->addRow(m_problem);
    connect(m_on, &QCheckBox::toggled, this, &AntiIdleEditor::refresh);
    connect(m_text, &QLineEdit::textChanged, this, &AntiIdleEditor::refresh);
    connect(m_seconds, &QSpinBox::valueChanged, this, &AntiIdleEditor::changed);
    setValue({});
}

void AntiIdleEditor::refresh() {
    m_seconds->setEnabled(m_on->isChecked());
    m_text->setEnabled(m_on->isChecked());
    const std::string text = m_text->text().toStdString();
    const auto r = st::sessions::unescape(text);
    if (!m_on->isChecked()) m_problem->setText({});
    else if (text.empty()) m_problem->setText(tr("There is no text to send."));
    else if (!r.bytes) m_problem->setText(tr("Text: %1").arg(QString::fromStdString(r.error)));
    else m_problem->setText(tr("It is typed into whatever runs in the session at that moment, also while it is locked. Never at a password prompt that SecureTerminal recognises."));
    emit changed();
}

void AntiIdleEditor::setValue(const AntiIdle& v) {
    m_on->setChecked(v.enabled);
    m_seconds->setValue(v.seconds);
    m_text->setText(QString::fromStdString(v.text));
    refresh();
}

AntiIdle AntiIdleEditor::value() const {
    AntiIdle v;
    v.enabled = m_on->isChecked();
    v.seconds = m_seconds->value();
    v.text = m_text->text().toStdString();
    return v;
}

}  // namespace st::ui
