#include "ui/ShortcutEditorDialog.h"

#include "ui/ThemeColors.h"

#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace st::ui {

namespace {

constexpr int kIdRole = Qt::UserRole;

QString categoryName(ActionCategory c) {
    switch (c) {
        case ActionCategory::Application: return QObject::tr("Application");
        case ActionCategory::Session: return QObject::tr("Session");
        case ActionCategory::Terminal: return QObject::tr("Terminal");
    }
    return {};
}

QString keysText(const QList<QKeySequence>& keys) {
    QStringList parts;
    for (const QKeySequence& k : keys) parts << k.toString(QKeySequence::NativeText);
    return parts.join(QStringLiteral(", "));
}

}  // namespace

ShortcutEditorDialog::ShortcutEditorDialog(const ShortcutMap& current, QWidget* parent) : QDialog(parent), m_map(current) {
    setWindowTitle(tr("Keyboard Shortcuts"));
    auto* layout = new QVBoxLayout(this);

    m_filter = new QLineEdit(this);
    m_filter->setAccessibleName(tr("Filter commands"));  // Phase 12: no label names it
    m_filter->setPlaceholderText(tr("Filter actions"));
    m_filter->setClearButtonEnabled(true);
    layout->addWidget(m_filter);

    m_table = new QTreeWidget(this);
    m_table->setAccessibleName(tr("Commands and their shortcuts"));  // Phase 12: no label names it
    m_table->setColumnCount(3);
    m_table->setHeaderLabels({tr("Action"), tr("Category"), tr("Shortcut")});
    m_table->setRootIsDecorated(false);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    layout->addWidget(m_table, 1);

    auto* row = new QHBoxLayout();
    row->addWidget(new QLabel(tr("New shortcut:"), this));
    m_keyEdit = new QKeySequenceEdit(this);
    m_keyEdit->setMaximumSequenceLength(1);  // single chords only
    m_keyEdit->setToolTip(tr("Press the new key combination for the selected action"));
    m_keyEdit->setAccessibleName(tr("New shortcut"));  // Phase 13: UI Automation (the field inside is its own element)
    if (auto* inner = m_keyEdit->findChild<QLineEdit*>()) inner->setAccessibleName(tr("New shortcut"));
    row->addWidget(m_keyEdit, 1);
    m_clear = new QPushButton(tr("Remove Shortcut"), this);
    m_reset = new QPushButton(tr("Reset"), this);
    auto* resetAllButton = new QPushButton(tr("Reset All"), this);
    row->addWidget(m_clear);
    row->addWidget(m_reset);
    row->addWidget(resetAllButton);
    layout->addLayout(row);

    m_problem = new QLabel(this);
    m_problem->setWordWrap(true);
    setTextTone(m_problem, TextTone::Error);
    layout->addWidget(m_problem);

    auto* note = new QLabel(tr("Plain Ctrl+letter, Alt+letter, plain function keys (except F6) and navigation keys are reserved for "
                               "programs running in the terminal and cannot be assigned. Ctrl+C with a selection, Ctrl+Insert, "
                               "Ctrl+V and Shift+Insert always copy and paste."),
                            this);
    note->setWordWrap(true);
    layout->addWidget(note);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    layout->addWidget(buttons);

    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(m_filter, &QLineEdit::textChanged, this, &ShortcutEditorDialog::applyFilter);
    connect(m_table, &QTreeWidget::itemSelectionChanged, this, &ShortcutEditorDialog::onSelectionChanged);
    connect(m_keyEdit, &QKeySequenceEdit::editingFinished, this, [this] {
        const QKeySequence key = m_keyEdit->keySequence();
        if (!key.isEmpty()) assignToSelected(key);
        m_keyEdit->clear();
    });
    connect(m_clear, &QPushButton::clicked, this, &ShortcutEditorDialog::clearSelected);
    connect(m_reset, &QPushButton::clicked, this, &ShortcutEditorDialog::resetSelected);
    connect(resetAllButton, &QPushButton::clicked, this, &ShortcutEditorDialog::resetAll);

    populate();
    resize(720, 560);
}

void ShortcutEditorDialog::populate() {
    m_table->clear();
    for (const ActionDef& d : actionDefs()) {
        auto* item = new QTreeWidgetItem(m_table);
        item->setData(0, kIdRole, static_cast<int>(d.id));
        item->setText(0, QCoreApplication::translate("Actions", d.text));
        item->setText(1, categoryName(d.category));
        refreshRow(item);
    }
    m_table->sortItems(1, Qt::AscendingOrder);
    applyFilter();
    onSelectionChanged();
}

void ShortcutEditorDialog::refreshRow(QTreeWidgetItem* item) {
    const auto id = static_cast<ActionId>(item->data(0, kIdRole).toInt());
    item->setText(2, keysText(m_map.keys(id)));
    QFont f = item->font(2);
    f.setBold(!m_map.isDefault(id));  // customised bindings stand out
    item->setFont(2, f);
}

void ShortcutEditorDialog::applyFilter() {
    const QString needle = m_filter->text().trimmed();
    for (int i = 0; i < m_table->topLevelItemCount(); ++i) {
        QTreeWidgetItem* item = m_table->topLevelItem(i);
        const bool match = needle.isEmpty() || item->text(0).contains(needle, Qt::CaseInsensitive) ||
                           item->text(2).contains(needle, Qt::CaseInsensitive);
        item->setHidden(!match);
    }
}

std::optional<ActionId> ShortcutEditorDialog::selected() const {
    const auto items = m_table->selectedItems();
    if (items.isEmpty()) return std::nullopt;
    return static_cast<ActionId>(items.first()->data(0, kIdRole).toInt());
}

void ShortcutEditorDialog::onSelectionChanged() {
    const bool any = selected().has_value();
    m_keyEdit->setEnabled(any);
    m_clear->setEnabled(any);
    m_reset->setEnabled(any && !m_map.isDefault(*selected()));
    showProblem({});
}

void ShortcutEditorDialog::selectAction(ActionId id) {
    for (int i = 0; i < m_table->topLevelItemCount(); ++i) {
        QTreeWidgetItem* item = m_table->topLevelItem(i);
        if (item->data(0, kIdRole).toInt() == static_cast<int>(id)) {
            m_table->setCurrentItem(item);
            item->setSelected(true);
            return;
        }
    }
}

bool ShortcutEditorDialog::assignToSelected(const QKeySequence& key) {
    const auto id = selected();
    if (!id) return false;
    if (const BindProblem p = m_map.setKeys(*id, {key})) {
        showProblem(p.describe(key));
        return false;
    }
    for (int i = 0; i < m_table->topLevelItemCount(); ++i) refreshRow(m_table->topLevelItem(i));
    onSelectionChanged();
    return true;
}

void ShortcutEditorDialog::clearSelected() {
    if (const auto id = selected()) {
        (void)m_map.setKeys(*id, {});
        for (int i = 0; i < m_table->topLevelItemCount(); ++i) refreshRow(m_table->topLevelItem(i));
        onSelectionChanged();
    }
}

void ShortcutEditorDialog::resetSelected() {
    if (const auto id = selected()) {
        m_map.reset(*id);  // takes its default keys back from any action they were moved to
        for (int i = 0; i < m_table->topLevelItemCount(); ++i) refreshRow(m_table->topLevelItem(i));
        onSelectionChanged();
    }
}

void ShortcutEditorDialog::resetAll() {
    m_map.resetAll();
    for (int i = 0; i < m_table->topLevelItemCount(); ++i) refreshRow(m_table->topLevelItem(i));
    onSelectionChanged();
}

QString ShortcutEditorDialog::problemText() const { return m_problem->text(); }

void ShortcutEditorDialog::showProblem(const QString& text) {
    m_problem->setText(text);
    m_problem->setVisible(!text.isEmpty());
}

}  // namespace st::ui
