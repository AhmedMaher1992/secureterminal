#include "ui/CredentialSetsDialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QVBoxLayout>

#include "security/SecureString.h"
#include "sessions/SessionManager.h"
#include "ui/ThemeColors.h"

namespace st::ui {

using namespace st::sessions;

namespace {
QString q(const std::string& s) { return QString::fromUtf8(s.data(), static_cast<qsizetype>(s.size())); }
std::string u8(const QString& s) { return s.toUtf8().toStdString(); }
}  // namespace

// ---------------------------------------------------------------------------------------------------- editor

CredentialSetEditor::CredentialSetEditor(SessionManager& manager, CredentialSet set, QWidget* parent)
    : QDialog(parent), m_manager(manager), m_set(std::move(set)) {
    setWindowTitle(m_set.id.empty() ? tr("New Credential Set") : tr("Edit Credential Set"));
    setMinimumWidth(460);
    m_name = new QLineEdit(q(m_set.name), this);
    m_user = new QLineEdit(q(m_set.username), this);
    m_user->setPlaceholderText(tr("empty = the session's own user name"));
    m_kind = new QComboBox(this);
    m_kind->addItem(tr("Password"), static_cast<int>(CredentialKind::Password));
    m_kind->addItem(tr("Key passphrase"), static_cast<int>(CredentialKind::Passphrase));
    m_kind->setCurrentIndex(m_kind->findData(static_cast<int>(m_set.kind)));
    m_alwaysAsk = new QCheckBox(tr("Always ask; never store it"), this);
    m_alwaysAsk->setChecked(m_set.alwaysAsk);
    m_secretLabel = new QLabel(this);
    m_secret = new QLineEdit(this);
    m_secret->setEchoMode(QLineEdit::Password);
    m_secretLabel->setBuddy(m_secret);
    m_state = new QLabel(this);
    m_state->setWordWrap(true);
    m_remove = new QCheckBox(tr("Remove the saved secret from the Windows credential store"), this);
    if (!m_set.id.empty()) {
        const auto state = manager.credentialSetSecretState(m_set.id);
        m_hasSecret = state.ok() && (state.value() == SecretState::Present || state.value() == SecretState::Missing);
        if (state.ok() && state.value() == SecretState::Missing) {
            m_state->setText(tr("A secret was saved but is no longer in the credential store; enter it again to repair."));
        } else if (state.ok() && state.value() == SecretState::StoreUnavailable) {
            m_state->setText(tr("The Windows credential store could not be read."));
        }
    }
    auto* note = new QLabel(tr("The secret is kept only in the Windows credential store. An export of sessions contains the name of the set, nothing else."), this);
    note->setWordWrap(true);
    m_problem = new QLabel(this);
    m_problem->setWordWrap(true);
    setTextTone(m_problem, TextTone::Error);
    m_problem->hide();
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &CredentialSetEditor::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &CredentialSetEditor::reject);

    auto* form = new QFormLayout;
    form->addRow(tr("Name"), m_name);
    form->addRow(tr("User name"), m_user);
    form->addRow(tr("Kind"), m_kind);
    form->addRow(QString(), m_alwaysAsk);
    form->addRow(m_secretLabel, m_secret);
    form->addRow(QString(), m_state);
    form->addRow(QString(), m_remove);
    auto* layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addWidget(note);
    layout->addWidget(m_problem);
    layout->addStretch();
    layout->addWidget(buttons);
    connect(m_kind, &QComboBox::currentIndexChanged, this, &CredentialSetEditor::refresh);
    connect(m_alwaysAsk, &QCheckBox::toggled, this, &CredentialSetEditor::refresh);
    connect(m_remove, &QCheckBox::toggled, this, &CredentialSetEditor::refresh);
    refresh();
}

void CredentialSetEditor::refresh() {
    const bool key = m_kind->currentData().toInt() == static_cast<int>(CredentialKind::Passphrase);
    const bool sameKind = m_kind->currentData().toInt() == static_cast<int>(m_set.kind);
    const bool ask = m_alwaysAsk->isChecked();
    m_secretLabel->setText(key ? tr("Key passphrase") : tr("Password"));
    if (ask) m_secret->clear();
    m_remove->setVisible(m_hasSecret && sameKind && !ask);
    m_secret->setEnabled(!ask && !(m_remove->isVisibleTo(this) && m_remove->isChecked()));
    m_secret->setPlaceholderText(ask                        ? tr("asked for at every connection")
                                 : m_hasSecret && sameKind ? tr("(leave empty to keep the saved one)")
                                                           : tr("empty = asked for when connecting"));
    if (m_hasSecret && (ask || !sameKind)) m_state->setText(tr("The saved secret will be removed."));
    else if (m_hasSecret && m_state->text() == tr("The saved secret will be removed.")) m_state->clear();
    m_state->setVisible(!m_state->text().isEmpty());
}

void CredentialSetEditor::accept() {
    CredentialSet edited = m_set;
    edited.name = u8(m_name->text().trimmed());
    edited.username = u8(m_user->text().trimmed());
    edited.kind = static_cast<CredentialKind>(m_kind->currentData().toInt());
    edited.alwaysAsk = m_alwaysAsk->isChecked();
    auto saved = m_set.id.empty() ? m_manager.createCredentialSet(edited) : m_manager.updateCredentialSet(edited);
    if (!saved.ok()) {
        m_problem->setText(q(saved.error().message));
        m_problem->show();
        return;
    }
    const bool removeIt = m_remove->isVisibleTo(this) && m_remove->isChecked();
    m_set = saved.value();  // a second attempt edits this set instead of creating another one
    Status status;
    if (removeIt) {
        status = m_manager.clearCredentialSetSecret(m_set.id);
    } else if (!edited.alwaysAsk && !m_secret->text().isEmpty()) {
        QByteArray bytes = m_secret->text().toUtf8();
        st::security::SecureString secret{std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size()))};
        st::security::secureZero(bytes.data(), static_cast<std::size_t>(bytes.size()));
        m_secret->clear();
        status = m_manager.setCredentialSetSecret(m_set.id, secret);
    }
    if (!status.ok()) {
        m_problem->setText(tr("The set was saved, but its secret was not: %1").arg(q(status.error().message)));
        m_problem->show();
        return;
    }
    QDialog::accept();
}

void CredentialSetEditor::reject() {
    m_secret->clear();
    QDialog::reject();
}

// ------------------------------------------------------------------------------------------------------ list

CredentialSetsDialog::CredentialSetsDialog(SessionManager& manager, QWidget* parent) : QDialog(parent), m_manager(manager) {
    setWindowTitle(tr("Credential Sets"));
    resize(560, 380);
    confirm = [this](const QString& question) {
        QMessageBox box(QMessageBox::Warning, tr("Delete Credential Set"), question, QMessageBox::NoButton, this);
        QPushButton* del = box.addButton(tr("Delete"), QMessageBox::DestructiveRole);
        QPushButton* keep = box.addButton(tr("Keep"), QMessageBox::RejectRole);
        box.setDefaultButton(keep);
        box.setEscapeButton(keep);
        box.exec();
        return box.clickedButton() == del;
    };
    auto* note = new QLabel(tr("A credential set is a user name and a password that several sessions share. Choose the set in the session editor, "
                               "page Authentication."),
                            this);
    note->setWordWrap(true);
    m_list = new QListWidget(this);
    m_list->setAccessibleName(tr("Credential sets"));
    m_details = new QLabel(this);
    m_details->setWordWrap(true);
    auto* add = new QPushButton(tr("New..."), this);
    m_edit = new QPushButton(tr("Edit..."), this);
    m_delete = new QPushButton(tr("Delete..."), this);
    auto* side = new QVBoxLayout;
    for (auto* b : {add, m_edit, m_delete}) {
        b->setAutoDefault(false);
        side->addWidget(b);
    }
    side->addStretch();
    auto* middle = new QHBoxLayout;
    middle->addWidget(m_list, 1);
    middle->addLayout(side);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    auto* layout = new QVBoxLayout(this);
    layout->addWidget(note);
    layout->addLayout(middle, 1);
    layout->addWidget(m_details);
    layout->addWidget(buttons);
    connect(add, &QPushButton::clicked, this, &CredentialSetsDialog::addSet);
    connect(m_edit, &QPushButton::clicked, this, &CredentialSetsDialog::editSelected);
    connect(m_delete, &QPushButton::clicked, this, &CredentialSetsDialog::deleteSelected);
    connect(m_list, &QListWidget::itemActivated, this, &CredentialSetsDialog::editSelected);
    connect(m_list, &QListWidget::currentItemChanged, this, &CredentialSetsDialog::refresh);
    m_observer = manager.addObserver([this](const Change& c) {
        if (c.kind == Change::Kind::CredentialSets || c.kind == Change::Kind::Sessions) reload();
    });
    reload();
}

CredentialSetsDialog::~CredentialSetsDialog() { m_manager.removeObserver(m_observer); }

QString CredentialSetsDialog::selectedId() const {
    const auto* item = m_list->currentItem();
    return item != nullptr ? item->data(Qt::UserRole).toString() : QString();
}

void CredentialSetsDialog::reload() {
    const QString keep = selectedId();
    {
        const QSignalBlocker quiet(m_list);
        m_list->clear();
        if (const auto sets = m_manager.listCredentialSets(); sets.ok()) {
            for (const auto& s : sets.value()) {
                auto* item = new QListWidgetItem(q(s.name), m_list);
                item->setData(Qt::UserRole, q(s.id));
                if (q(s.id) == keep) m_list->setCurrentItem(item);
            }
        }
        if (m_list->currentItem() == nullptr && m_list->count() > 0) m_list->setCurrentRow(0);
    }
    refresh();
}

void CredentialSetsDialog::refresh() {
    const QString id = selectedId();
    m_edit->setEnabled(!id.isEmpty());
    m_delete->setEnabled(!id.isEmpty());
    if (id.isEmpty()) {
        m_details->setText(tr("No credential set yet."));
        return;
    }
    const auto set = m_manager.getCredentialSet(u8(id));
    const auto users = m_manager.sessionsUsing(u8(id));
    const auto state = m_manager.credentialSetSecretState(u8(id));
    if (!set.ok()) return;
    QString secret;
    if (set.value().alwaysAsk) secret = tr("always asks");
    else if (state.ok() && state.value() == SecretState::Present) secret = tr("saved in the Windows credential store");
    else if (state.ok() && state.value() == SecretState::Missing) secret = tr("saved before, but no longer in the Windows credential store");
    else if (state.ok() && state.value() == SecretState::StoreUnavailable) secret = tr("the Windows credential store could not be read");
    else secret = tr("not saved; asked for when connecting");
    m_details->setText(tr("User name: %1. %2: %3. Used by %n session(s).", nullptr, users.ok() ? static_cast<int>(users.value().size()) : 0)
                           .arg(set.value().username.empty() ? tr("the session's own") : q(set.value().username),
                                set.value().kind == CredentialKind::Passphrase ? tr("Key passphrase") : tr("Password"), secret));
}

void CredentialSetsDialog::addSet() {
    CredentialSetEditor editor(m_manager, CredentialSet{}, this);
    editor.exec();
    for (int i = 0; i < m_list->count(); ++i) {
        if (!editor.savedId().empty() && m_list->item(i)->data(Qt::UserRole).toString() == q(editor.savedId())) m_list->setCurrentRow(i);
    }
}

void CredentialSetsDialog::editSelected() {
    const auto set = m_manager.getCredentialSet(u8(selectedId()));
    if (!set.ok()) return;
    CredentialSetEditor(m_manager, set.value(), this).exec();
}

void CredentialSetsDialog::deleteSelected() {
    const QString id = selectedId();
    const auto set = m_manager.getCredentialSet(u8(id));
    const auto users = m_manager.sessionsUsing(u8(id));
    if (!set.ok() || !users.ok()) return;
    QString text = tr("Delete the credential set \"%1\"? Its saved secret is removed from the Windows credential store.").arg(q(set.value().name));
    if (!users.value().empty()) {
        constexpr std::size_t kShown = 10;
        QStringList names;
        for (std::size_t i = 0; i < std::min(kShown, users.value().size()); ++i) names << q(users.value()[i].name);
        QString list = names.join(QLatin1Char('\n'));
        if (users.value().size() > kShown) list += QLatin1Char('\n') + tr("and %1 more").arg(users.value().size() - kShown);
        text += QStringLiteral("\n\n") + tr("%n session(s) use it. They stay and ask for their password from then on:", nullptr, static_cast<int>(users.value().size())) +
                QStringLiteral("\n\n") + list;
    }
    if (!confirm(text)) return;
    if (const auto status = m_manager.deleteCredentialSet(u8(id)); !status.ok()) {
        QMessageBox::warning(this, tr("Delete Credential Set"), q(status.error().message));
    }
}

}  // namespace st::ui
