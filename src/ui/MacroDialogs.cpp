#include "ui/MacroDialogs.h"

#include "ui/ThemeColors.h"

#include <QCheckBox>
#include <algorithm>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QVBoxLayout>

#include "sessions/SessionManager.h"

namespace st::ui {

using st::sessions::ButtonAction;
using st::sessions::Macro;
using st::sessions::MacroButton;
using st::sessions::MacroStep;
using st::sessions::MacroStepKind;

namespace {

enum Column { KindCol, TextCol, RegexCol, TimeoutCol, EnterCol, ColumnCount };

const std::pair<MacroStepKind, const char*> kKinds[] = {
    {MacroStepKind::SendText, QT_TRANSLATE_NOOP("MacroEditorDialog", "Send text")},
    {MacroStepKind::SendKey, QT_TRANSLATE_NOOP("MacroEditorDialog", "Send key")},
    {MacroStepKind::WaitFor, QT_TRANSLATE_NOOP("MacroEditorDialog", "Wait for")},
    {MacroStepKind::Pause, QT_TRANSLATE_NOOP("MacroEditorDialog", "Pause")},
    {MacroStepKind::SendCredential, QT_TRANSLATE_NOOP("MacroEditorDialog", "Send saved password")},
    {MacroStepKind::Stop, QT_TRANSLATE_NOOP("MacroEditorDialog", "Stop")},
};

QString errorText(const st::sessions::Error& e) {
    QString text = QString::fromStdString(e.message);
    if (!e.issues.empty()) text = QString::fromStdString(st::sessions::summarize(e.issues));
    return text;
}

}  // namespace

// ------------------------------------------------------------------------------------------- macro editor

MacroEditorDialog::MacroEditorDialog(st::sessions::SessionManager& manager, Macro macro, const QString& note, QWidget* parent)
    : QDialog(parent), m_manager(manager), m_macro(std::move(macro)) {
    setWindowTitle(m_macro.id.empty() ? tr("New Macro") : tr("Edit Macro"));
    resize(760, 460);
    auto* layout = new QVBoxLayout(this);
    m_note = new QLabel(note, this);
    m_note->setWordWrap(true);
    m_note->setVisible(!note.isEmpty());
    layout->addWidget(m_note);
    auto* form = new QFormLayout;
    m_name = new QLineEdit(QString::fromStdString(m_macro.name), this);
    m_description = new QLineEdit(QString::fromStdString(m_macro.description), this);
    form->addRow(tr("&Name:"), m_name);
    form->addRow(tr("&Description:"), m_description);
    layout->addLayout(form);
    m_table = new QTableWidget(0, ColumnCount, this);
    m_table->setAccessibleName(tr("Macro steps"));  // Phase 12: no label names it
    m_table->setHorizontalHeaderLabels({tr("Step"), tr("Text, key or pattern"), tr("Regex"), tr("Timeout / pause (ms)"), tr("Enter")});
    m_table->horizontalHeader()->setSectionResizeMode(TextCol, QHeaderView::Stretch);
    // Wide enough for the header (Phase 12 gallery: "Timeout / pause (ms)" was cut to "meout / pause (m").
    m_table->horizontalHeader()->setSectionResizeMode(TimeoutCol, QHeaderView::ResizeToContents);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setToolTip(tr("A macro only sends what is written here. Keys: %1. \"Send saved password\" sends the saved password "
                           "of the pane's own session and stores nothing.")
                            .arg(QStringLiteral("Enter, Tab, Escape, Backspace, Up, Down, Left, Right, Home, End, PageUp, PageDown, "
                                                "Insert, Delete, F1-F12, Ctrl+A-Ctrl+Z")));
    layout->addWidget(m_table, 1);
    m_hint = new QLabel(this);
    m_hint->setObjectName(QStringLiteral("stepHint"));
    m_hint->setWordWrap(true);
    setTextTone(m_hint, TextTone::Error);
    m_hint->setVisible(false);
    layout->addWidget(m_hint);
    auto* rowButtons = new QHBoxLayout;
    auto* add = new QPushButton(tr("&Add Step"), this);
    auto* remove = new QPushButton(tr("&Remove"), this);
    auto* up = new QPushButton(tr("Move &Up"), this);
    auto* down = new QPushButton(tr("Move Do&wn"), this);  // &D is Description (Phase 12)
    rowButtons->addWidget(add);
    rowButtons->addWidget(remove);
    rowButtons->addWidget(up);
    rowButtons->addWidget(down);
    rowButtons->addStretch(1);
    layout->addLayout(rowButtons);
    connect(add, &QPushButton::clicked, this, [this] {
        const int at = m_table->currentRow() < 0 ? m_table->rowCount() : m_table->currentRow() + 1;
        addRow(MacroStep{}, at);
        m_table->selectRow(at);
    });
    connect(remove, &QPushButton::clicked, this, [this] {
        if (m_table->currentRow() >= 0) m_table->removeRow(m_table->currentRow());
        updateHint();
        fixTabOrder();
    });
    m_rowButtons = {add, remove, up, down};
    connect(up, &QPushButton::clicked, this, [this] { moveRow(-1); });
    connect(down, &QPushButton::clicked, this, [this] { moveRow(1); });
    auto* box = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    connect(box, &QDialogButtonBox::accepted, this, [this] {
        if (save()) accept();
    });
    connect(box, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(box);
    m_box = box;
    setSteps(m_macro.steps);
}

void MacroEditorDialog::fixTabOrder() {
    // The kind and timeout boxes inside the table joined the focus chain where Qt put them and Tab wrapped from the
    // last one back to Name, so the table, its buttons, Save and Cancel could not be reached (Phase 12,
    // test_dialog_checks). Reading order: Name, Description, the table, each row's kind and timeout, the row buttons,
    // Save, Cancel.
    if (m_box == nullptr) return;
    QList<QWidget*> chain{m_name, m_description, m_table};
    for (int r = 0; r < m_table->rowCount(); ++r) {
        if (QWidget* k = m_table->cellWidget(r, KindCol)) chain << k;
        if (QWidget* t = m_table->cellWidget(r, TimeoutCol)) chain << t;
    }
    for (QPushButton* b : m_rowButtons) chain << b;
    for (QAbstractButton* b : m_box->buttons()) chain << b;
    for (int i = 1; i < chain.size(); ++i) QWidget::setTabOrder(chain[i - 1], chain[i]);
}

void MacroEditorDialog::setSteps(const std::vector<MacroStep>& steps) {
    m_table->setRowCount(0);
    for (const auto& s : steps) addRow(s);
    updateHint();
    fixTabOrder();
}

void MacroEditorDialog::updateHint() {
    // The same rule validation applies when saving, shown while editing: a saved password only answers a prompt the
    // macro waited for.
    QStringList problems;
    MacroStepKind previous = MacroStepKind::Stop;
    for (int r = 0; r < m_table->rowCount(); ++r) {
        const auto* box = qobject_cast<QComboBox*>(m_table->cellWidget(r, KindCol));
        if (box == nullptr) continue;
        const auto kind = static_cast<MacroStepKind>(box->currentData().toInt());
        if (kind == MacroStepKind::SendCredential && (r == 0 || previous != MacroStepKind::WaitFor)) {
            problems << tr("Step %1: a \"Send saved password\" step must directly follow a \"Wait for\" step (the prompt it "
                           "answers).")
                            .arg(r + 1);
        }
        previous = kind;
    }
    m_hint->setText(problems.join(QLatin1Char('\n')));
    m_hint->setVisible(!problems.isEmpty());
}

void MacroEditorDialog::addRow(const MacroStep& step, int at) {
    const int row = at < 0 ? m_table->rowCount() : at;
    m_table->insertRow(row);
    auto* kind = new QComboBox(m_table);
    kind->setAccessibleName(tr("Step kind"));
    for (const auto& [k, text] : kKinds) kind->addItem(tr(text), static_cast<int>(k));
    kind->setCurrentIndex(kind->findData(static_cast<int>(step.kind)));
    m_table->setCellWidget(row, KindCol, kind);
    m_table->setItem(row, TextCol, new QTableWidgetItem(QString::fromStdString(step.text)));
    auto* regex = new QTableWidgetItem;
    regex->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    regex->setCheckState(step.regex ? Qt::Checked : Qt::Unchecked);
    m_table->setItem(row, RegexCol, regex);
    auto* timeout = new QSpinBox(m_table);
    timeout->setAccessibleName(tr("Timeout or pause (ms)"));
    timeout->setRange(0, 600000);
    timeout->setSingleStep(100);
    timeout->setValue(step.timeoutMs);
    m_table->setCellWidget(row, TimeoutCol, timeout);
    auto* enter = new QTableWidgetItem;
    enter->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    enter->setCheckState(step.appendEnter ? Qt::Checked : Qt::Unchecked);
    m_table->setItem(row, EnterCol, enter);
    connect(kind, &QComboBox::currentIndexChanged, this, [this, kind] {
        for (int r = 0; r < m_table->rowCount(); ++r) {
            if (m_table->cellWidget(r, KindCol) == kind) updateRow(r);
        }
        updateHint();
    });
    updateRow(row);
    if (m_hint != nullptr) updateHint();
    fixTabOrder();
}

void MacroEditorDialog::updateRow(int row) {
    const auto kind = static_cast<MacroStepKind>(qobject_cast<QComboBox*>(m_table->cellWidget(row, KindCol))->currentData().toInt());
    const bool hasText = kind == MacroStepKind::SendText || kind == MacroStepKind::SendKey || kind == MacroStepKind::WaitFor;
    QTableWidgetItem* text = m_table->item(row, TextCol);
    text->setFlags(hasText ? (Qt::ItemIsEditable | Qt::ItemIsEnabled | Qt::ItemIsSelectable) : Qt::ItemIsSelectable);
    if (!hasText) text->setText(QString());  // a credential, pause or stop step carries no text
    m_table->cellWidget(row, TimeoutCol)->setEnabled(kind == MacroStepKind::WaitFor || kind == MacroStepKind::Pause);
    const bool enter = kind == MacroStepKind::SendText || kind == MacroStepKind::SendCredential;
    m_table->item(row, EnterCol)->setFlags(enter ? (Qt::ItemIsUserCheckable | Qt::ItemIsEnabled | Qt::ItemIsSelectable) : Qt::ItemIsSelectable);
    if (!enter) m_table->item(row, EnterCol)->setCheckState(Qt::Unchecked);
    m_table->item(row, RegexCol)->setFlags(kind == MacroStepKind::WaitFor ? (Qt::ItemIsUserCheckable | Qt::ItemIsEnabled | Qt::ItemIsSelectable)
                                                                          : Qt::ItemIsSelectable);
    if (kind != MacroStepKind::WaitFor) m_table->item(row, RegexCol)->setCheckState(Qt::Unchecked);
}

void MacroEditorDialog::moveRow(int delta) {
    const int row = m_table->currentRow();
    const int to = row + delta;
    if (row < 0 || to < 0 || to >= m_table->rowCount()) return;
    Macro m = edited();
    std::swap(m.steps[static_cast<std::size_t>(row)], m.steps[static_cast<std::size_t>(to)]);
    setSteps(m.steps);
    m_table->selectRow(to);
}

Macro MacroEditorDialog::edited() const {
    Macro m = m_macro;
    m.name = m_name->text().trimmed().toStdString();
    m.description = m_description->text().trimmed().toStdString();
    m.steps.clear();
    for (int r = 0; r < m_table->rowCount(); ++r) {
        MacroStep s;
        s.kind = static_cast<MacroStepKind>(qobject_cast<QComboBox*>(m_table->cellWidget(r, KindCol))->currentData().toInt());
        s.text = m_table->item(r, TextCol)->text().toStdString();
        s.regex = m_table->item(r, RegexCol)->checkState() == Qt::Checked;
        s.timeoutMs = qobject_cast<QSpinBox*>(m_table->cellWidget(r, TimeoutCol))->value();
        s.appendEnter = m_table->item(r, EnterCol)->checkState() == Qt::Checked;
        m.steps.push_back(std::move(s));
    }
    return m;
}

bool MacroEditorDialog::save() {
    Macro m = edited();
    auto result = m.id.empty() ? m_manager.createMacro(m) : m_manager.updateMacro(m);
    if (!result.ok()) {
        m_error = errorText(result.error());
        if (!m_quiet) QMessageBox::warning(this, tr("Macro not saved"), m_error);
        return false;
    }
    m_macro = result.value();
    m_error.clear();
    return true;
}

// ------------------------------------------------------------------------------------------- button editor

ButtonEditorDialog::ButtonEditorDialog(st::sessions::SessionManager& manager, MacroButton button,
                                       std::optional<std::pair<std::string, QString>> session, QWidget* parent)
    : QDialog(parent), m_manager(manager), m_button(std::move(button)), m_session(std::move(session)) {
    setWindowTitle(m_button.id.empty() ? tr("New Command") : tr("Edit Command"));
    auto* layout = new QVBoxLayout(this);
    auto* form = new QFormLayout;
    m_label = new QLineEdit(QString::fromStdString(m_button.label), this);
    m_label->setMaxLength(255);
    form->addRow(tr("&Name:"), m_label);
    m_folder = new QComboBox(this);
    if (auto folders = m_manager.listCommandFolders(); folders.ok()) {
        for (const auto& f : folders.value()) m_folder->addItem(QString::fromStdString(f.name), QString::fromStdString(f.id));
    }
    m_folder->setCurrentIndex(std::max(0, m_folder->findData(QString::fromStdString(m_button.folderId))));
    form->addRow(tr("&Folder:"), m_folder);
    m_scope = new QComboBox(this);
    m_scope->addItem(tr("All sessions"), QString());
    if (m_button.sessionId && (!m_session || m_session->first != *m_button.sessionId)) {
        auto s = m_manager.getSession(*m_button.sessionId);
        m_scope->addItem(tr("Only \"%1\"").arg(s.ok() ? QString::fromStdString(s.value().name) : tr("(deleted session)")),
                         QString::fromStdString(*m_button.sessionId));
    }
    if (m_session) m_scope->addItem(tr("Only \"%1\"").arg(m_session->second), QString::fromStdString(m_session->first));
    m_scope->setCurrentIndex(m_button.sessionId ? m_scope->findData(QString::fromStdString(*m_button.sessionId)) : 0);
    form->addRow(tr("&Shown for:"), m_scope);
    m_runMacro = new QRadioButton(tr("Run a &macro:"), this);
    m_macroBox = new QComboBox(this);
    m_macroBox->setAccessibleName(tr("Macro to run"));  // Phase 12: its radio button is not a label
    if (auto macros = m_manager.listMacros(); macros.ok()) {
        for (const auto& m : macros.value()) m_macroBox->addItem(QString::fromStdString(m.name), QString::fromStdString(m.id));
    }
    if (m_button.macroId) m_macroBox->setCurrentIndex(m_macroBox->findData(QString::fromStdString(*m_button.macroId)));
    form->addRow(m_runMacro, m_macroBox);
    m_sendText = new QRadioButton(tr("Send &text:"), this);
    m_text = new QPlainTextEdit(QString::fromStdString(m_button.sendText), this);
    m_text->setTabChangesFocus(true);
    m_text->setPlaceholderText(tr("One or more lines"));
    m_text->setFixedHeight(4 * fontMetrics().lineSpacing() + 12);
    m_text->setAccessibleName(tr("Text to send"));  // Phase 12: its radio button is not a label
    form->addRow(m_sendText, m_text);
    m_enter = new QCheckBox(tr("Press &Enter after the text"), this);
    m_enter->setChecked(m_button.appendEnter);
    form->addRow(QString(), m_enter);
    (m_button.action == ButtonAction::RunMacro ? m_runMacro : m_sendText)->setChecked(true);
    using st::sessions::CommandTarget;
    m_target = new QComboBox(this);
    m_target->addItem(tr("The active pane"), static_cast<int>(CommandTarget::Active));
    m_target->addItem(tr("Panes I choose each time"), static_cast<int>(CommandTarget::Choose));
    m_target->addItem(tr("This window (shows its panes first)"), static_cast<int>(CommandTarget::Window));
    m_target->addItem(tr("All windows (shows the panes first)"), static_cast<int>(CommandTarget::AllWindows));
    m_target->setCurrentIndex(m_target->findData(static_cast<int>(m_button.target)));
    form->addRow(tr("&Goes to:"), m_target);
    layout->addLayout(form);
    auto* hint = new QLabel(tr("A folder can be shown as a button bar. Before a command goes to more than the active pane, its targets are shown."), this);
    hint->setWordWrap(true);
    layout->addWidget(hint);
    auto* box = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    connect(box, &QDialogButtonBox::accepted, this, [this] {
        if (save()) accept();
    });
    connect(box, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(box);
}

bool ButtonEditorDialog::save() {
    MacroButton b = m_button;
    b.label = m_label->text().trimmed().toStdString();
    b.folderId = m_folder->currentData().toString().toStdString();
    b.target = static_cast<st::sessions::CommandTarget>(m_target->currentData().toInt());
    const QString scope = m_scope->currentData().toString();
    b.sessionId = scope.isEmpty() ? std::nullopt : std::optional<std::string>(scope.toStdString());
    if (m_runMacro->isChecked()) {
        b.action = ButtonAction::RunMacro;
        const QString id = m_macroBox->currentData().toString();
        b.macroId = id.isEmpty() ? std::nullopt : std::optional<std::string>(id.toStdString());
        b.sendText.clear();
        b.appendEnter = false;
    } else {
        b.action = ButtonAction::SendText;
        b.macroId.reset();
        b.sendText = m_text->toPlainText().toStdString();
        b.appendEnter = m_enter->isChecked();
    }
    auto result = b.id.empty() ? m_manager.createButton(b) : m_manager.updateButton(b);
    if (!result.ok()) {
        m_error = errorText(result.error());
        if (!m_quiet) QMessageBox::warning(this, tr("Command not saved"), m_error);
        return false;
    }
    m_button = result.value();
    m_error.clear();
    return true;
}

// ------------------------------------------------------------------------------------------------ targets

TargetDialog::TargetDialog(const QString& what, const std::vector<std::pair<st::workspace::PaneId, QString>>& panes,
                           std::optional<st::workspace::PaneId> active, QWidget* parent, const std::vector<st::workspace::PaneId>& checked)
    : QDialog(parent) {
    setWindowTitle(tr("Run on Several Panes"));
    resize(480, 360);  // the names of the sessions are what this dialog is about
    auto* layout = new QVBoxLayout(this);
    layout->addWidget(new QLabel(tr("Send %1 to:").arg(what), this));
    m_list = new QListWidget(this);
    m_list->setAccessibleName(tr("Target panes"));  // Phase 12: no label names it
    for (const auto& [id, title] : panes) {
        auto* item = new QListWidgetItem(title, m_list);
        item->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled);
        const bool on = checked.empty() ? active && *active == id : std::find(checked.begin(), checked.end(), id) != checked.end();
        item->setCheckState(on ? Qt::Checked : Qt::Unchecked);
        m_ids.push_back(id);
    }
    layout->addWidget(m_list, 1);
    m_warning = new QLabel(this);
    m_warning->setWordWrap(true);
    m_warning->setObjectName(QStringLiteral("targetWarning"));
    layout->addWidget(m_warning);
    auto* box = new QDialogButtonBox(this);
    m_send = box->addButton(tr("Send"), QDialogButtonBox::AcceptRole);
    auto* cancel = box->addButton(QDialogButtonBox::Cancel);
    cancel->setDefault(true);
    cancel->setFocus();
    m_send->setAutoDefault(false);
    connect(box, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(box, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(box);
    connect(m_list, &QListWidget::itemChanged, this, [this] { update(); });
    update();
}

std::vector<st::workspace::PaneId> TargetDialog::chosen() const {
    std::vector<st::workspace::PaneId> out;
    for (int i = 0; i < m_list->count(); ++i) {
        if (m_list->item(i)->checkState() == Qt::Checked) out.push_back(m_ids[static_cast<std::size_t>(i)]);
    }
    return out;
}

void TargetDialog::update() {
    const auto n = static_cast<int>(chosen().size());
    m_send->setEnabled(n > 0);
    m_send->setText(n > 1 ? tr("Send to %1 Panes").arg(n) : tr("Send"));
    // The same warning as broadcast input: every selected pane receives the input as if it was typed there.
    m_warning->setText(n > 1 ? tr("Broadcast: everything is sent to %1 panes as if it was typed in each of them, commands included. "
                                  "A \"Send saved password\" step sends each pane's own saved password.")
                                   .arg(n)
                             : QString());
    m_warning->setVisible(n > 1);
}

// ------------------------------------------------------------------------------------------------ manager

MacroManagerDialog::MacroManagerDialog(st::sessions::SessionManager& manager, std::optional<std::pair<std::string, QString>> session,
                                       QWidget* parent)
    : QDialog(parent), m_manager(manager), m_session(std::move(session)) {
    setWindowTitle(tr("Macros and Buttons"));
    resize(640, 420);
    // Two columns above a Close button (Phase 12 gallery: there was no button to close the dialog).
    auto* outer = new QVBoxLayout(this);
    auto* layout = new QHBoxLayout;
    outer->addLayout(layout, 1);
    auto column = [this, layout](const QString& title, QListWidget*& list) {
        auto* v = new QVBoxLayout;
        v->addWidget(new QLabel(title, this));
        list = new QListWidget(this);
        list->setAccessibleName(title);
        v->addWidget(list, 1);
        layout->addLayout(v, 1);
        return v;
    };
    auto* macroColumn = column(tr("Macros"), m_macros);
    auto* macroButtons = new QHBoxLayout;
    auto* newMacro = new QPushButton(tr("New..."), this);
    auto* record = new QPushButton(tr("Record..."), this);
    auto* editMacro = new QPushButton(tr("Edit..."), this);
    auto* deleteMacro = new QPushButton(tr("Delete"), this);
    for (auto* b : {newMacro, record, editMacro, deleteMacro}) macroButtons->addWidget(b);
    macroColumn->addLayout(macroButtons);
    auto* buttonColumn = column(tr("Buttons"), m_buttons);
    auto* buttonButtons = new QHBoxLayout;
    auto* newButton = new QPushButton(tr("New..."), this);
    auto* editButton = new QPushButton(tr("Edit..."), this);
    auto* deleteButton = new QPushButton(tr("Delete"), this);
    for (auto* b : {newButton, editButton, deleteButton}) buttonButtons->addWidget(b);
    buttonColumn->addLayout(buttonButtons);
    auto* closeBox = new QDialogButtonBox(QDialogButtonBox::Close, this);  // created last: last in the Tab order
    connect(closeBox, &QDialogButtonBox::rejected, this, &QDialog::reject);
    outer->addWidget(closeBox);
    connect(newMacro, &QPushButton::clicked, this, [this] { this->editMacro(true); });
    connect(editMacro, &QPushButton::clicked, this, [this] { this->editMacro(false); });
    connect(m_macros, &QListWidget::itemDoubleClicked, this, [this] { this->editMacro(false); });
    connect(record, &QPushButton::clicked, this, [this] {
        emit recordRequested();
        accept();
    });
    connect(deleteMacro, &QPushButton::clicked, this, [this] {
        auto* item = m_macros->currentItem();
        if (item == nullptr) return;
        if (QMessageBox::question(this, tr("Delete macro"), tr("Delete \"%1\" and the buttons that run it?").arg(item->text())) != QMessageBox::Yes) return;
        (void)m_manager.deleteMacro(item->data(Qt::UserRole).toString().toStdString());
        reload();
    });
    connect(newButton, &QPushButton::clicked, this, [this] { this->editButton(true); });
    connect(editButton, &QPushButton::clicked, this, [this] { this->editButton(false); });
    connect(m_buttons, &QListWidget::itemDoubleClicked, this, [this] { this->editButton(false); });
    connect(deleteButton, &QPushButton::clicked, this, [this] {
        auto* item = m_buttons->currentItem();
        if (item == nullptr) return;
        (void)m_manager.deleteButton(item->data(Qt::UserRole).toString().toStdString());
        reload();
    });
    reload();
}

void MacroManagerDialog::reload() {
    m_macros->clear();
    m_buttons->clear();
    if (auto macros = m_manager.listMacros(); macros.ok()) {
        for (const auto& m : macros.value()) {
            auto* item = new QListWidgetItem(tr("%1 (%n step(s))", nullptr, static_cast<int>(m.steps.size())).arg(QString::fromStdString(m.name)), m_macros);
            item->setData(Qt::UserRole, QString::fromStdString(m.id));
        }
    }
    if (auto buttons = m_manager.listButtons(); buttons.ok()) {
        for (const auto& b : buttons.value()) {
            QString scope = tr("all sessions");
            if (b.sessionId) {
                auto s = m_manager.getSession(*b.sessionId);
                scope = s.ok() ? QString::fromStdString(s.value().name) : tr("deleted session");
            }
            auto* item = new QListWidgetItem(QStringLiteral("%1 [%2]").arg(QString::fromStdString(b.label), scope), m_buttons);
            item->setData(Qt::UserRole, QString::fromStdString(b.id));
        }
    }
}

void MacroManagerDialog::editMacro(bool create) {
    Macro m;
    if (!create) {
        auto* item = m_macros->currentItem();
        if (item == nullptr) return;
        auto loaded = m_manager.getMacro(item->data(Qt::UserRole).toString().toStdString());
        if (!loaded.ok()) return;
        m = loaded.value();
    } else {
        m.steps.push_back(MacroStep{});
    }
    MacroEditorDialog dialog(m_manager, m, QString(), this);
    if (dialog.exec() == QDialog::Accepted) reload();
}

void MacroManagerDialog::editButton(bool create) {
    MacroButton b;
    if (!create) {
        auto* item = m_buttons->currentItem();
        if (item == nullptr) return;
        auto buttons = m_manager.listButtons();
        if (!buttons.ok()) return;
        const std::string id = item->data(Qt::UserRole).toString().toStdString();
        const auto it = std::find_if(buttons.value().begin(), buttons.value().end(), [&](const MacroButton& x) { return x.id == id; });
        if (it == buttons.value().end()) return;
        b = *it;
    }
    ButtonEditorDialog dialog(m_manager, b, m_session, this);
    if (dialog.exec() == QDialog::Accepted) reload();
}

}  // namespace st::ui
