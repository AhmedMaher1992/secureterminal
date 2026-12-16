#include "ui/SessionImportDialog.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>
#include <algorithm>

#include "sessions/SessionManager.h"

namespace st::ui {

using st::sessions::ImportPlan;

namespace {
QString kindText(ImportPlan::Kind k) {
    switch (k) {
        case ImportPlan::Kind::Folder: return QObject::tr("Folder");
        case ImportPlan::Kind::Profile: return QObject::tr("Profile");
        case ImportPlan::Kind::Session: return QObject::tr("Session");
        case ImportPlan::Kind::Macro: return QObject::tr("Macro");
        case ImportPlan::Kind::Button: return QObject::tr("Button");
    }
    return {};
}
QString statusText(const ImportPlan::Item& i) {
    switch (i.status) {
        case ImportPlan::Status::New: return QObject::tr("New");
        case ImportPlan::Status::Existing: return QObject::tr("Already there");
        case ImportPlan::Status::Conflict: return QObject::tr("Conflict: %1").arg(QString::fromStdString(i.problem));
        case ImportPlan::Status::Invalid: return QObject::tr("Invalid: %1").arg(QString::fromStdString(i.problem));
    }
    return {};
}
}  // namespace

SessionImportDialog::SessionImportDialog(st::sessions::SessionManager& manager, st::sessions::ImportBundle bundle, QWidget* parent)
    : QDialog(parent), m_manager(manager), m_bundle(std::move(bundle)), m_plan(st::sessions::planImport(manager, m_bundle)) {
    setWindowTitle(tr("Import sessions"));
    resize(820, 520);
    auto* layout = new QVBoxLayout(this);
    m_summary = new QLabel(this);
    m_summary->setWordWrap(true);
    layout->addWidget(m_summary);
    m_table = new QTableWidget(static_cast<int>(m_plan.items.size()), 4, this);
    m_table->setAccessibleName(tr("Items to import"));  // Phase 12: no label names it
    m_table->setObjectName(QStringLiteral("importPreview"));
    m_table->setHorizontalHeaderLabels({tr("Kind"), tr("Name"), tr("Status"), tr("Action")});
    m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    for (int r = 0; r < static_cast<int>(m_plan.items.size()); ++r) {
        auto& item = m_plan.items[static_cast<std::size_t>(r)];
        m_table->setItem(r, 0, new QTableWidgetItem(kindText(item.kind)));
        m_table->setItem(r, 1, new QTableWidgetItem(QString::fromStdString(item.displayName)));
        m_table->setItem(r, 2, new QTableWidgetItem(statusText(item)));
        if (item.status == ImportPlan::Status::Conflict) {
            auto* action = new QComboBox(m_table);
            action->addItem(tr("Skip"), static_cast<int>(ImportPlan::Action::Skip));
            action->addItem(tr("Import as copy"), static_cast<int>(ImportPlan::Action::ImportAsCopy));
            connect(action, &QComboBox::currentIndexChanged, this, [this, r, action] {
                m_plan.items[static_cast<std::size_t>(r)].action = static_cast<ImportPlan::Action>(action->currentData().toInt());
            });
            m_table->setCellWidget(r, 3, action);
        } else {
            m_table->setItem(r, 3, new QTableWidgetItem(item.action == ImportPlan::Action::Import ? tr("Import") : tr("Skip")));
        }
    }
    layout->addWidget(m_table, 3);
    // Macros and commands are shown in full before they are accepted.
    m_detail = new QPlainTextEdit(this);
    m_detail->setObjectName(QStringLiteral("importDetail"));
    m_detail->setAccessibleName(tr("What the selected macro or command sends"));
    m_detail->setReadOnly(true);
    m_detail->setTabChangesFocus(true);
    m_detail->setPlaceholderText(tr("Select a macro or a command to see what it sends."));
    m_detail->setVisible(std::any_of(m_plan.items.begin(), m_plan.items.end(), [](const ImportPlan::Item& i) { return !i.detail.empty(); }));
    layout->addWidget(m_detail, 1);
    connect(m_table, &QTableWidget::currentCellChanged, this, [this](int row) {
        m_detail->setPlainText(row >= 0 ? QString::fromStdString(m_plan.items[static_cast<std::size_t>(row)].detail) : QString());
    });
    QStringList notes;
    for (const auto& n : m_bundle.notes) notes << QString::fromStdString(n);
    m_summary->setText(tr("%1 new, %2 already there, %3 conflicts (skipped unless you choose \"Import as copy\"), %4 invalid. "
                          "Existing data is never replaced. Imported forwarding rules start disabled; agent forwarding is "
                          "switched off. Passwords are not part of an export.%5")
                           .arg(m_plan.count(ImportPlan::Status::New))
                           .arg(m_plan.count(ImportPlan::Status::Existing))
                           .arg(m_plan.count(ImportPlan::Status::Conflict))
                           .arg(m_plan.count(ImportPlan::Status::Invalid))
                           .arg(notes.isEmpty() ? QString() : QStringLiteral("\n") + notes.join(QLatin1Char('\n'))));
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    auto* import = buttons->addButton(tr("Import"), QDialogButtonBox::AcceptRole);
    connect(import, &QPushButton::clicked, this, [this] {
        importNow();
        accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
}

st::sessions::ImportReport SessionImportDialog::importNow() {
    m_report = st::sessions::applyImport(m_manager, m_bundle, m_plan);
    return m_report;
}

}  // namespace st::ui
