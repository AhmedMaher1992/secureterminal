#include "ui/AutoStartDialog.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <functional>
#include <map>

#include "sessions/SessionManager.h"
#include "ui/ThemeColors.h"

namespace st::ui {

using st::sessions::AutoStartItem;
using Kind = AutoStartItem::Kind;

namespace {
constexpr int kKindRole = Qt::UserRole;
constexpr int kIdRole = Qt::UserRole + 1;
QString q(const std::string& s) { return QString::fromStdString(s); }
}  // namespace

AutoStartDialog::AutoStartDialog(st::sessions::SessionManager& manager, QWidget* parent) : QDialog(parent), m_manager(manager) {
    setWindowTitle(tr("Auto Sessions"));
    resize(520, 520);
    auto* layout = new QVBoxLayout(this);
    auto* intro = new QLabel(tr("These open every time SecureTerminal starts, next to what the startup choice opens. A folder means every session in it. "
                                "A connection that fails does not hold up the others."), this);
    intro->setWordWrap(true);
    layout->addWidget(intro);
    m_tree = new QTreeWidget(this);
    m_tree->setHeaderHidden(true);
    m_tree->setAccessibleName(tr("Sessions and folders to open at start"));
    m_tree->setObjectName(QStringLiteral("autoStartTree"));
    layout->addWidget(m_tree, 1);
    auto* form = new QFormLayout;
    m_snapshot = new QComboBox(this);
    m_snapshot->addItem(tr("(none)"), QString());
    form->addRow(tr("&Snapshot:"), m_snapshot);
    layout->addLayout(form);
    m_summary = new QLabel(this);
    layout->addWidget(m_summary);
    m_problem = new QLabel(this);
    m_problem->setWordWrap(true);
    setTextTone(m_problem, TextTone::Error);
    m_problem->hide();
    layout->addWidget(m_problem);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    connect(buttons, &QDialogButtonBox::accepted, this, &AutoStartDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);

    std::vector<AutoStartItem> current;
    if (auto items = m_manager.autoStart(); items.ok()) current = items.value();
    const auto isOn = [&](Kind kind, const std::string& id) { return std::find(current.begin(), current.end(), AutoStartItem{kind, id}) != current.end(); };
    const auto folders = m_manager.listFolders();
    const auto sessions = m_manager.listSessions();
    if (folders.ok() && sessions.ok()) {
        const std::function<void(QTreeWidgetItem*, const std::optional<std::string>&, int)> fill = [&](QTreeWidgetItem* parent, const std::optional<std::string>& id,
                                                                                                        int depth) {
            const auto add = [&](const QString& text, Kind kind, const std::string& itemId) {
                auto* item = new QTreeWidgetItem(QStringList{text});
                item->setData(0, kKindRole, static_cast<int>(kind));
                item->setData(0, kIdRole, q(itemId));
                item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsUserCheckable);
                item->setCheckState(0, isOn(kind, itemId) ? Qt::Checked : Qt::Unchecked);
                if (parent != nullptr) parent->addChild(item);
                else m_tree->addTopLevelItem(item);
                return item;
            };
            for (const auto& f : folders.value()) {
                if (f.parentId != id || depth > 64) continue;
                QTreeWidgetItem* item = add(tr("%1 (folder)").arg(q(f.name)), Kind::Folder, f.id);
                fill(item, f.id, depth + 1);
                item->setExpanded(true);
            }
            for (const auto& s : sessions.value()) {
                if (s.folderId == id) add(q(s.name), Kind::Session, s.id);
            }
        };
        fill(nullptr, std::nullopt, 0);
        m_tree->expandAll();
    }
    if (const auto snapshots = m_manager.listSnapshots(); snapshots.ok()) {
        for (const auto& s : snapshots.value()) {
            m_snapshot->addItem(q(s.name), q(s.id));
            if (isOn(Kind::Snapshot, s.id)) m_snapshot->setCurrentIndex(m_snapshot->count() - 1);
        }
    }
    connect(m_tree, &QTreeWidget::itemChanged, this, &AutoStartDialog::refresh);
    connect(m_snapshot, &QComboBox::currentIndexChanged, this, &AutoStartDialog::refresh);
    refresh();
}

std::vector<AutoStartItem> AutoStartDialog::items() const {
    std::vector<AutoStartItem> out;
    for (QTreeWidgetItemIterator it(m_tree); *it != nullptr; ++it) {
        if ((*it)->checkState(0) != Qt::Checked) continue;
        out.push_back({static_cast<Kind>((*it)->data(0, kKindRole).toInt()), (*it)->data(0, kIdRole).toString().toStdString()});
    }
    if (const QString snapshot = m_snapshot->currentData().toString(); !snapshot.isEmpty()) out.push_back({Kind::Snapshot, snapshot.toStdString()});
    return out;
}

void AutoStartDialog::refresh() {
    int sessions = 0, folders = 0;
    for (const auto& i : items()) {
        sessions += i.kind == Kind::Session ? 1 : 0;
        folders += i.kind == Kind::Folder ? 1 : 0;
    }
    m_summary->setText(tr("Chosen: %1, %2").arg(tr("%n session(s)", nullptr, sessions), tr("%n folder(s)", nullptr, folders)) +
                       (m_snapshot->currentIndex() > 0 ? tr(", one snapshot") : QString()));
}

void AutoStartDialog::accept() {
    if (const auto status = m_manager.setAutoStart(items()); !status.ok()) {
        m_problem->setText(q(status.error().message));
        m_problem->show();
        return;
    }
    QDialog::accept();
}

}  // namespace st::ui
