#include "ui/LockWidgets.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QVBoxLayout>
#include <algorithm>

#include "ui/TabMarks.h"
#include "ui/ThemeColors.h"
#include "ui/WorkspaceController.h"

namespace st::ui {

using st::security::SecureString;

namespace {
// Only a padlock: the connection of what is locked can be open, lost or failed, and a lock does not say which.
class Padlock : public QWidget {
public:
    Padlock(int side, QWidget* parent) : QWidget(parent) {
        setFixedSize(side, side);
        setObjectName(QStringLiteral("padlock"));
        setAccessibleName(LockPanel::tr("Locked"));
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter painter(this);
        painter.setPen(palette().color(QPalette::WindowText));
        drawMark(painter, rect(), Mark::Locked);
    }
};

// The field's text as a secret; the field is emptied.
SecureString take(QLineEdit* field) {
    QByteArray bytes = field->text().toUtf8();
    field->clear();
    SecureString secret{std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size()))};
    st::security::secureZero(bytes.data(), static_cast<std::size_t>(bytes.size()));
    return secret;
}
}  // namespace

// ----------------------------------------------------------------------------------------------------- panel

LockPanel::LockPanel(WorkspaceController& controller, LockScope scope, std::uint64_t id, bool strip, QWidget* parent)
    : QWidget(parent), m_controller(controller), m_scope(scope), m_id(id) {
    setObjectName(QStringLiteral("lockPanel"));
    setAutoFillBackground(true);
    auto* padlock = new Padlock(strip ? 16 : 32, this);
    m_text = new QLabel(this);
    m_text->setTextFormat(Qt::PlainText);
    m_text->setWordWrap(!strip);
    m_password = new QLineEdit(this);
    m_password->setEchoMode(QLineEdit::Password);
    m_password->setPlaceholderText(tr("Password"));
    m_password->setAccessibleName(tr("Password to unlock"));
    // Never too narrow for its own hint, also in a toolbar that shares its row.
    m_password->setMinimumWidth(fontMetrics().horizontalAdvance(m_password->placeholderText()) + 2 * fontMetrics().height());
    m_password->setMaximumWidth(std::max(m_password->minimumWidth(), fontMetrics().averageCharWidth() * 40));
    m_unlock = new QPushButton(tr("Unlock"), this);
    m_message = new QLabel(this);
    m_message->setTextFormat(Qt::PlainText);
    setTextTone(m_message, TextTone::Error);
    auto* entry = new QHBoxLayout;
    m_unlock->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    if (!strip) entry->addStretch(1);
    entry->addWidget(m_password, 4);
    entry->addWidget(m_unlock);
    if (!strip) entry->addStretch(1);
    if (strip) {
        auto* layout = new QHBoxLayout(this);
        layout->setContentsMargins(6, 3, 6, 3);
        layout->addWidget(padlock);
        layout->addWidget(m_text);
        layout->addLayout(entry);
        layout->addWidget(m_message, 1);
    } else {
        auto* box = new QVBoxLayout;
        m_text->setAlignment(Qt::AlignCenter);
        m_message->setAlignment(Qt::AlignCenter);
        box->addWidget(padlock, 0, Qt::AlignHCenter);
        box->addWidget(m_text);
        box->addLayout(entry);
        box->addWidget(m_message);
        auto* across = new QHBoxLayout;
        across->addStretch(1);
        across->addLayout(box, 2);
        across->addStretch(1);
        auto* layout = new QVBoxLayout(this);
        layout->addStretch(1);
        layout->addLayout(across);
        layout->addStretch(2);
    }
    setFocusProxy(m_password);
    connect(m_password, &QLineEdit::returnPressed, this, &LockPanel::submit);
    connect(m_unlock, &QPushButton::clicked, this, &LockPanel::submit);
    m_wait.setInterval(500);
    connect(&m_wait, &QTimer::timeout, this, &LockPanel::refresh);
}

void LockPanel::setText(const QString& what) { m_text->setText(what); }

void LockPanel::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    refresh();
}

void LockPanel::hideEvent(QHideEvent* event) {
    m_password->clear();
    m_wait.stop();
    QWidget::hideEvent(event);
}

// The wait belongs to the program, so it can also come from an attempt at another pane.
void LockPanel::refresh() {
    const auto wait = m_controller.locks().waitMs();
    m_password->setEnabled(wait <= 0);
    m_unlock->setEnabled(wait <= 0);
    if (wait > 0) {
        m_message->setText(tr("Too many wrong passwords. Wait %n second(s).", nullptr, static_cast<int>((wait + 999) / 1000)));
        if (!m_wait.isActive()) m_wait.start();
    } else if (m_wait.isActive()) {
        m_wait.stop();
        m_message->clear();
        if (isVisible()) m_password->setFocus();
    }
}

void LockPanel::submit() {
    if (!m_unlock->isEnabled()) return;
    m_unlock->setEnabled(false);
    m_message->clear();
    QPointer<LockPanel> self(this);
    m_controller.locks().unlock(m_scope, m_id, take(m_password), [self](const QString& problem) {
        if (!self || problem.isEmpty()) return;  // unlocked: the panel is gone or about to go
        self->m_unlock->setEnabled(true);
        self->m_message->setText(problem);
        self->refresh();
        if (self->m_password->isEnabled()) self->m_password->setFocus();
    });
}

// ---------------------------------------------------------------------------------------------------- dialog

LockDialog::LockDialog(WorkspaceController& controller, LockScope scope, std::vector<st::workspace::PaneId> panes, st::workspace::WindowId window, QWidget* parent)
    : QDialog(parent), m_controller(controller), m_scope(scope), m_panes(std::move(panes)), m_window(window) {
    setWindowTitle(scope == LockScope::All ? tr("Lock All Windows") : scope == LockScope::Window ? tr("Lock Window") : tr("Lock Session"));
    setObjectName(QStringLiteral("lockDialog"));
    setMinimumWidth(440);
    auto* note = new QLabel(tr("Connections stay open, but nobody can type, close or move anything until the password is entered. This does not "
                               "replace locking Windows: whoever can use your Windows account can end SecureTerminal."),
                            this);
    note->setWordWrap(true);
    m_password = new QLineEdit(this);
    m_repeat = new QLineEdit(this);
    for (auto* field : {m_password, m_repeat}) field->setEchoMode(QLineEdit::Password);
    m_hide = new QCheckBox(tr("Hide the output while it is locked"), this);
    m_hide->setChecked(true);
    m_hint = new QLabel(this);
    m_hint->setWordWrap(true);
    auto* form = new QFormLayout;
    form->addRow(tr("Password"), m_password);
    form->addRow(tr("Repeat password"), m_repeat);
    form->addRow(QString(), m_hide);
    auto* forgotten = new QLabel(tr("The password is only for this lock and is not stored. If you forget it, only ending the program helps, and that "
                                    "ends the connections."),
                                 this);
    forgotten->setWordWrap(true);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    m_lock = buttons->addButton(tr("Lock"), QDialogButtonBox::AcceptRole);
    connect(buttons, &QDialogButtonBox::accepted, this, &LockDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &LockDialog::reject);
    auto* layout = new QVBoxLayout(this);
    layout->addWidget(note);
    layout->addLayout(form);
    layout->addWidget(m_hint);
    layout->addWidget(forgotten);
    layout->addStretch();
    layout->addWidget(buttons);
    for (auto* field : {m_password, m_repeat}) connect(field, &QLineEdit::textChanged, this, &LockDialog::refresh);
    refresh();
}

void LockDialog::refresh() {
    const bool same = m_password->text() == m_repeat->text();
    QString hint;
    if (!m_password->text().isEmpty() && !m_repeat->text().isEmpty() && !same) hint = tr("The two passwords differ.");
    else if (!m_password->text().isEmpty() && m_password->text().size() < 6) hint = tr("This password is short and easy to guess.");
    m_hint->setText(hint);
    m_lock->setEnabled(!m_locking && same && !m_password->text().isEmpty());
}

void LockDialog::accept() {
    if (!m_lock->isEnabled()) return;
    m_locking = true;
    SecureString password = take(m_password);
    m_repeat->clear();
    refresh();
    m_hint->setText(tr("Locking..."));
    QPointer<LockDialog> self(this);
    const auto done = [self](const QString& problem) {
        if (!self) return;
        self->m_locking = false;
        if (problem.isEmpty()) {
            self->QDialog::accept();
        } else {
            self->m_hint->setText(problem);
        }
    };
    LockService& locks = m_controller.locks();
    if (m_scope == LockScope::All) locks.lockAll(std::move(password), m_hide->isChecked(), done);
    else if (m_scope == LockScope::Window) locks.lockWindow(m_window, std::move(password), m_hide->isChecked(), done);
    else locks.lockPanes(m_panes, std::move(password), m_hide->isChecked(), done);
}

void LockDialog::reject() {
    m_password->clear();
    m_repeat->clear();
    QDialog::reject();
}

}  // namespace st::ui
