#include "ui/SnapshotDialogs.h"

#include <QCheckBox>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QVBoxLayout>

#include "sessions/SessionManager.h"
#include "ui/ThemeColors.h"
#include "workspace/WorkspaceState.h"

namespace st::ui {

namespace {
QString q(const std::string& s) { return QString::fromStdString(s); }

QString describe(int windows, int tabs, int panes) {
    return QObject::tr("%1, %2, %3").arg(QObject::tr("%n window(s)", nullptr, windows), QObject::tr("%n tab(s)", nullptr, tabs), QObject::tr("%n pane(s)", nullptr, panes));
}

int panesOf(const st::workspace::NodeSnapshot& n) { return n.leaf ? 1 : panesOf(*n.first) + panesOf(*n.second); }
}  // namespace

// ------------------------------------------------------------------------------------------------- save

SaveSnapshotDialog::SaveSnapshotDialog(st::sessions::SessionManager& manager, SnapshotSource source, bool severalWindows, QWidget* parent)
    : QDialog(parent), m_manager(manager), m_source(std::move(source)) {
    setWindowTitle(tr("Save Snapshot"));
    auto* layout = new QVBoxLayout(this);
    auto* intro = new QLabel(tr("A snapshot remembers which sessions are open, with their windows, tabs and splits. It contains no passwords "
                                "and nothing that a terminal shows."), this);
    intro->setWordWrap(true);
    layout->addWidget(intro);
    auto* form = new QFormLayout;
    m_name = new QLineEdit(this);
    m_name->setMaxLength(255);
    form->addRow(tr("&Name:"), m_name);
    m_thisWindow = new QCheckBox(tr("Only &this window"), this);
    m_thisWindow->setVisible(severalWindows);
    form->addRow(QString(), m_thisWindow);
    layout->addLayout(form);
    m_summary = new QLabel(this);
    m_summary->setWordWrap(true);
    layout->addWidget(m_summary);
    m_problem = new QLabel(this);
    m_problem->setWordWrap(true);
    setTextTone(m_problem, TextTone::Error);
    m_problem->hide();
    layout->addWidget(m_problem);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    m_save = buttons->button(QDialogButtonBox::Save);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, this, &SaveSnapshotDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(m_thisWindow, &QCheckBox::toggled, this, &SaveSnapshotDialog::refresh);
    connect(m_name, &QLineEdit::textChanged, this, &SaveSnapshotDialog::refresh);
    confirmReplace = [this](const QString& name) {
        return QMessageBox::question(this, tr("Save Snapshot"), tr("A snapshot named \"%1\" already exists. Replace it?").arg(name),
                                     QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes;
    };
    refresh();
    setMinimumWidth(420);
}

void SaveSnapshotDialog::refresh() {
    const SnapshotContent c = m_source(m_thisWindow->isChecked());
    QString text = c.tabs == 0 ? tr("Nothing that is open can be part of a snapshot.") : tr("The snapshot will contain %1.").arg(describe(c.windows, c.tabs, c.panes));
    if (c.leftOut > 0) {
        text += QLatin1Char(' ') + tr("%n Quick Connect pane(s) are left out, because they are not saved sessions. Save them as sessions first to include them.",
                                      nullptr, c.leftOut);
    }
    m_summary->setText(text);
    m_problem->hide();
    m_save->setEnabled(c.tabs > 0 && !m_name->text().trimmed().isEmpty());
}

void SaveSnapshotDialog::accept() {
    if (!m_save->isEnabled()) return;
    const SnapshotContent c = m_source(m_thisWindow->isChecked());
    const std::string name = m_name->text().trimmed().toStdString();
    auto saved = m_manager.saveSnapshot(name, c.json, false);
    if (!saved.ok() && saved.error().code == st::sessions::ErrorCode::Duplicate) {
        if (!confirmReplace(m_name->text().trimmed())) return;
        saved = m_manager.saveSnapshot(name, c.json, true);
    }
    if (!saved.ok()) {
        m_problem->setText(q(saved.error().message));
        m_problem->show();
        return;
    }
    m_saved = saved.value();
    QDialog::accept();
}

// ----------------------------------------------------------------------------------------------- manage

SnapshotManagerDialog::SnapshotManagerDialog(st::sessions::SessionManager& manager, SnapshotSource source, QWidget* parent)
    : QDialog(parent), m_manager(manager), m_source(std::move(source)) {
    setWindowTitle(tr("Snapshots"));
    resize(560, 360);
    auto* layout = new QVBoxLayout(this);
    auto* row = new QHBoxLayout;
    m_list = new QListWidget(this);
    m_list->setAccessibleName(tr("Snapshots"));
    row->addWidget(m_list, 1);
    auto* side = new QVBoxLayout;
    const auto add = [&](const QString& text, void (SnapshotManagerDialog::*slot)()) {
        auto* b = new QPushButton(text, this);
        side->addWidget(b);
        connect(b, &QPushButton::clicked, this, slot);
        return b;
    };
    m_open = add(tr("&Open"), &SnapshotManagerDialog::openSelected);
    m_rename = add(tr("&Rename..."), &SnapshotManagerDialog::renameSelected);
    m_replace = add(tr("Replace with &Current"), &SnapshotManagerDialog::replaceSelected);
    m_replace->setToolTip(tr("Stores the windows, tabs and splits that are open now under this name"));
    m_delete = add(tr("&Delete"), &SnapshotManagerDialog::deleteSelected);
    side->addStretch(1);
    row->addLayout(side);
    layout->addLayout(row, 1);
    m_details = new QLabel(this);
    m_details->setWordWrap(true);
    layout->addWidget(m_details);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
    connect(m_list, &QListWidget::currentRowChanged, this, &SnapshotManagerDialog::refresh);
    connect(m_list, &QListWidget::itemActivated, this, &SnapshotManagerDialog::openSelected);
    confirm = [this](const QString& question) {
        return QMessageBox::question(this, tr("Snapshots"), question, QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes;
    };
    askName = [this](const QString& current) -> std::optional<QString> {
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("Rename Snapshot"), tr("Name:"), QLineEdit::Normal, current, &ok);
        return ok ? std::optional(name) : std::nullopt;
    };
    m_observer = m_manager.addObserver([this](const st::sessions::Change& c) {
        if (c.kind == st::sessions::Change::Kind::Snapshots) reload();
    });
    reload();
}

SnapshotManagerDialog::~SnapshotManagerDialog() { m_manager.removeObserver(m_observer); }

QString SnapshotManagerDialog::selectedId() const {
    const QListWidgetItem* item = m_list->currentItem();
    return item != nullptr ? item->data(Qt::UserRole).toString() : QString();
}

void SnapshotManagerDialog::reload() {
    const QString before = selectedId();
    m_list->clear();
    if (const auto all = m_manager.listSnapshots(); all.ok()) {
        for (const auto& s : all.value()) {
            auto* item = new QListWidgetItem(q(s.name), m_list);
            item->setData(Qt::UserRole, q(s.id));
            if (q(s.id) == before) m_list->setCurrentItem(item);
        }
    }
    if (m_list->currentRow() < 0 && m_list->count() > 0) m_list->setCurrentRow(0);
    refresh();
}

void SnapshotManagerDialog::refresh() {
    const QString id = selectedId();
    for (QPushButton* b : {m_open, m_rename, m_replace, m_delete}) b->setEnabled(!id.isEmpty());
    if (id.isEmpty()) {
        m_details->setText(tr("No snapshots yet. File > Save Snapshot... stores what is open now."));
        return;
    }
    const auto s = m_manager.getSnapshot(id.toStdString());
    if (!s.ok()) return;
    std::string why;
    const auto parsed = st::workspace::workspaceFromJson(s.value().json, &why);
    m_open->setEnabled(parsed.has_value());
    if (!parsed) {
        m_details->setText(tr("This snapshot cannot be opened: %1.").arg(q(why)));
        return;
    }
    int panes = 0;
    for (const auto& w : parsed->windows) {
        for (const auto& t : w.tabs) panes += panesOf(*t.root);
    }
    m_details->setText(tr("%1. Saved %2.").arg(describe(static_cast<int>(parsed->windows.size()), parsed->tabCount(), panes),
                                               QLocale().toString(QDateTime::fromMSecsSinceEpoch(s.value().modifiedAt), QLocale::ShortFormat)));
}

void SnapshotManagerDialog::openSelected() {
    if (!m_open->isEnabled()) return;
    m_chosen = selectedId();
    accept();
}

void SnapshotManagerDialog::renameSelected() {
    const QString id = selectedId();
    if (id.isEmpty()) return;
    const auto name = askName(m_list->currentItem()->text());
    if (!name) return;
    if (const auto status = m_manager.renameSnapshot(id.toStdString(), name->toStdString()); !status.ok()) m_details->setText(q(status.error().message));
}

void SnapshotManagerDialog::replaceSelected() {
    const QString id = selectedId();
    if (id.isEmpty()) return;
    const QString name = m_list->currentItem()->text();
    const SnapshotContent c = m_source(false);
    if (c.tabs == 0) {
        m_details->setText(tr("Nothing that is open can be part of a snapshot."));
        return;
    }
    if (!confirm(tr("Replace \"%1\" with what is open now (%2)?").arg(name, describe(c.windows, c.tabs, c.panes)))) return;
    if (const auto saved = m_manager.saveSnapshot(name.toStdString(), c.json, true); !saved.ok()) m_details->setText(q(saved.error().message));
}

void SnapshotManagerDialog::deleteSelected() {
    const QString id = selectedId();
    if (id.isEmpty() || !confirm(tr("Delete the snapshot \"%1\"? The sessions in it are not deleted.").arg(m_list->currentItem()->text()))) return;
    if (const auto status = m_manager.deleteSnapshot(id.toStdString()); !status.ok()) m_details->setText(q(status.error().message));
}

}  // namespace st::ui
