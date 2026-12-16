#include "ui/CommandPanel.h"

#include <QDropEvent>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <algorithm>

#include "sessions/SessionManager.h"
#include "ui/ButtonBar.h"
#include "ui/WorkspaceController.h"

namespace st::ui {

using namespace st::sessions;

namespace {

constexpr int kIdRole = Qt::UserRole + 1;

QString q(const std::string& s) { return QString::fromStdString(s); }

QString targetText(CommandTarget t) {
    switch (t) {
        case CommandTarget::Active: return CommandPanel::tr("active pane");
        case CommandTarget::Choose: return CommandPanel::tr("chosen panes");
        case CommandTarget::Window: return CommandPanel::tr("this window");
        case CommandTarget::AllWindows: return CommandPanel::tr("all windows");
    }
    return {};
}

}  // namespace

/// Commands are dragged between folders and within one; what was dropped goes to the store, and the tree is read again from it.
class CommandTree final : public QTreeWidget {
public:
    CommandTree(CommandPanel* panel) : QTreeWidget(panel), m_panel(panel) {}

protected:
    void dropEvent(QDropEvent* event) override {
        const auto ids = m_panel->selectedCommands();
        QTreeWidgetItem* at = itemAt(event->position().toPoint());
        event->setDropAction(Qt::IgnoreAction);  // the view itself moves nothing
        event->accept();
        if (ids.empty() || at == nullptr) return;
        QTreeWidgetItem* folder = at->type() == CommandPanel::FolderItem ? at : at->parent();
        if (folder == nullptr || folder->type() != CommandPanel::FolderItem) return;  // not among the macros
        int index = -1;
        if (at != folder) index = folder->indexOfChild(at) + (dropIndicatorPosition() == QAbstractItemView::BelowItem ? 1 : 0);
        if (index >= folder->childCount()) index = -1;
        m_panel->dropped(ids, folder->data(0, kIdRole).toString().toStdString(), index);
    }
    void keyPressEvent(QKeyEvent* event) override {
        if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) m_panel->runCurrent();
        else if (event->key() == Qt::Key_Delete) m_panel->deleteCurrent();
        else if (event->key() == Qt::Key_F2) m_panel->editCurrent();
        else QTreeWidget::keyPressEvent(event);
    }

private:
    CommandPanel* m_panel;
};

CommandPanel::CommandPanel(SessionManager* manager, WorkspaceController& controller, ButtonBar& runner, QWidget* parent)
    : QWidget(parent), m_manager(manager), m_controller(controller), m_runner(&runner) {
    m_filter = new QLineEdit(this);
    m_filter->setPlaceholderText(tr("Filter: name, folder or text"));
    m_filter->setAccessibleName(tr("Filter commands"));
    m_filter->setClearButtonEnabled(true);
    m_tree = new CommandTree(this);
    m_tree->setObjectName(QStringLiteral("commandTree"));
    m_tree->setAccessibleName(tr("Commands"));
    m_tree->setColumnCount(2);
    m_tree->setHeaderLabels({tr("Command"), tr("Sends")});
    m_tree->header()->setSectionResizeMode(0, QHeaderView::Interactive);
    m_tree->header()->setStretchLastSection(true);
    m_tree->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_tree->setDragEnabled(true);
    m_tree->setAcceptDrops(true);
    m_tree->setDropIndicatorShown(true);
    m_tree->setDragDropMode(QAbstractItemView::InternalMove);
    m_tree->setContextMenuPolicy(Qt::CustomContextMenu);
    m_tree->setTabKeyNavigation(false);
    m_run = new QPushButton(tr("Run"), this);
    m_edit = new QPushButton(tr("Edit..."), this);
    m_delete = new QPushButton(tr("Delete"), this);
    m_new = new QToolButton(this);
    m_new->setText(tr("New"));
    m_new->setAccessibleName(tr("New command, macro or folder"));
    m_new->setPopupMode(QToolButton::InstantPopup);
    auto* menu = new QMenu(m_new);
    menu->addAction(tr("New Command..."), this, &CommandPanel::newCommand);
    menu->addAction(tr("New Macro..."), this, [this] { emit editMacroRequested({}, true); });
    menu->addAction(tr("New Folder..."), this, &CommandPanel::newFolder);
    m_new->setMenu(menu);
    auto* buttons = new QHBoxLayout;
    buttons->addWidget(m_run);
    buttons->addWidget(m_new);
    buttons->addWidget(m_edit);
    buttons->addWidget(m_delete);
    buttons->addStretch(1);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(2, 2, 2, 2);
    layout->addWidget(m_filter);
    layout->addWidget(m_tree, 1);
    layout->addLayout(buttons);

    connect(m_filter, &QLineEdit::textChanged, this, &CommandPanel::applyFilter);
    connect(m_tree, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* item) {
        if (item->type() == CommandItem || item->type() == MacroItem) runCurrent();
    });
    connect(m_tree, &QTreeWidget::itemSelectionChanged, this, &CommandPanel::updateButtons);
    connect(m_tree, &QTreeWidget::itemCollapsed, this, [this](QTreeWidgetItem* i) { m_collapsed.insert(i->data(0, kIdRole).toString().toStdString()); });
    connect(m_tree, &QTreeWidget::itemExpanded, this, [this](QTreeWidgetItem* i) { m_collapsed.erase(i->data(0, kIdRole).toString().toStdString()); });
    connect(m_tree, &QWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        QMenu context;
        fillMenu(&context);
        context.exec(m_tree->viewport()->mapToGlobal(pos));
    });
    connect(m_run, &QPushButton::clicked, this, &CommandPanel::runCurrent);
    connect(m_edit, &QPushButton::clicked, this, &CommandPanel::editCurrent);
    connect(m_delete, &QPushButton::clicked, this, &CommandPanel::deleteCurrent);

    askName = [this](const QString& title, const QString& current) -> std::optional<QString> {
        bool ok = false;
        const QString name = QInputDialog::getText(this, title, tr("Name:"), QLineEdit::Normal, current, &ok);
        return ok ? std::optional(name) : std::nullopt;
    };
    askDeleteFolder = [this](const QString& folder, int commands, bool canMove) {
        QMessageBox box(QMessageBox::Question, tr("Delete Folder"), tr("The folder \"%1\" holds %n command(s).", nullptr, commands).arg(folder), QMessageBox::Cancel, this);
        QPushButton* move = canMove ? box.addButton(tr("Keep the Commands"), QMessageBox::AcceptRole) : nullptr;
        if (move != nullptr) move->setToolTip(tr("They move to the first other folder"));
        QPushButton* remove = box.addButton(tr("Delete Them, Too"), QMessageBox::DestructiveRole);
        box.setDefaultButton(QMessageBox::Cancel);
        box.exec();
        if (move != nullptr && box.clickedButton() == move) return FolderAnswer::MoveCommands;
        return box.clickedButton() == remove ? FolderAnswer::DeleteCommands : FolderAnswer::Cancel;
    };
    confirm = [this](const QString& question) {
        return QMessageBox::question(this, tr("Command Manager"), question, QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes;
    };
    if (m_manager != nullptr) {
        m_observer = m_manager->addObserver([this](const Change& c) {
            using K = Change::Kind;
            if ((c.kind != K::Buttons && c.kind != K::Macros && c.kind != K::Sessions) || m_reloadPending) return;
            m_reloadPending = true;
            QTimer::singleShot(0, this, [this] {
                m_reloadPending = false;
                reload();
            });
        });
    }
    connect(&m_controller, &WorkspaceController::activePaneChanged, this, &CommandPanel::updateButtons);
    reload();
    m_tree->setColumnWidth(0, 180);
}

CommandPanel::~CommandPanel() {
    if (m_manager != nullptr) m_manager->removeObserver(m_observer);
}

void CommandPanel::reload() {
    std::set<Id> selected;
    for (const auto* i : m_tree->selectedItems()) selected.insert(i->data(0, kIdRole).toString().toStdString());
    m_folders.clear();
    m_commands.clear();
    m_macros.clear();
    if (m_manager != nullptr) {
        if (auto f = m_manager->listCommandFolders(); f.ok()) m_folders = std::move(f).value();
        if (auto c = m_manager->listButtons(); c.ok()) m_commands = std::move(c).value();
        if (auto m = m_manager->listMacros(); m.ok()) m_macros = std::move(m).value();
    }
    std::map<Id, const Macro*> macros;
    for (const Macro& m : m_macros) macros[m.id] = &m;
    std::map<Id, std::string> sessions;  // only those that have commands of their own
    const QSignalBlocker quiet(m_tree);
    m_tree->setUpdatesEnabled(false);
    m_tree->clear();
    QList<QTreeWidgetItem*> top;
    std::map<Id, QTreeWidgetItem*> byFolder;
    for (const CommandFolder& f : m_folders) {
        auto* item = new QTreeWidgetItem(static_cast<QTreeWidget*>(nullptr), FolderItem);
        item->setText(0, q(f.name));
        item->setData(0, kIdRole, q(f.id));
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDropEnabled);
        byFolder[f.id] = item;
        top << item;
    }
    for (const MacroButton& c : m_commands) {
        const auto folder = byFolder.find(c.folderId);
        if (folder == byFolder.end()) continue;
        auto* item = new QTreeWidgetItem(folder->second, CommandItem);
        QString name = q(c.label);
        if (c.sessionId) {
            auto known = sessions.find(*c.sessionId);
            if (known == sessions.end()) {
                const auto s = m_manager->getSession(*c.sessionId);
                known = sessions.emplace(*c.sessionId, s.ok() ? s.value().name : std::string()).first;
            }
            name += tr(" (%1 only)").arg(q(known->second));
        }
        item->setText(0, name);
        QString sends;
        if (c.action == ButtonAction::RunMacro) {
            const auto m = c.macroId ? macros.find(*c.macroId) : macros.end();
            sends = tr("macro \"%1\"").arg(m != macros.end() ? q(m->second->name) : QString());
        } else {
            sends = q(c.sendText).simplified();
        }
        item->setText(1, sends);
        item->setToolTip(0, tr("%1\nTo: %2").arg(name, targetText(c.target)));
        item->setToolTip(1, c.action == ButtonAction::SendText ? q(c.sendText) : sends);
        item->setData(0, kIdRole, q(c.id));
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDragEnabled);
    }
    auto* group = new QTreeWidgetItem(static_cast<QTreeWidget*>(nullptr), MacroGroup);
    group->setText(0, tr("Macros"));
    group->setData(0, kIdRole, QStringLiteral("macros"));
    group->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    for (const Macro& m : m_macros) {
        auto* item = new QTreeWidgetItem(group, MacroItem);
        item->setText(0, q(m.name));
        item->setText(1, tr("%n step(s)", nullptr, static_cast<int>(m.steps.size())));
        item->setToolTip(0, m.description.empty() ? q(m.name) : q(m.description));
        item->setData(0, kIdRole, q(m.id));
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
    }
    top << group;
    m_tree->addTopLevelItems(top);
    for (QTreeWidgetItem* t : top) {
        t->setExpanded(m_collapsed.count(t->data(0, kIdRole).toString().toStdString()) == 0);
        QFont bold = m_tree->font();
        bold.setBold(true);
        t->setFont(0, bold);
        if (selected.count(t->data(0, kIdRole).toString().toStdString())) t->setSelected(true);
        for (int i = 0; i < t->childCount(); ++i) {
            if (selected.count(t->child(i)->data(0, kIdRole).toString().toStdString())) t->child(i)->setSelected(true);
        }
    }
    m_tree->setUpdatesEnabled(true);
    applyFilter();
}

void CommandPanel::applyFilter() {
    const QString text = m_filter->text().trimmed();
    for (int i = 0; i < m_tree->topLevelItemCount(); ++i) {
        QTreeWidgetItem* folder = m_tree->topLevelItem(i);
        const bool all = text.isEmpty() || folder->text(0).contains(text, Qt::CaseInsensitive);
        int shown = 0;
        for (int k = 0; k < folder->childCount(); ++k) {
            QTreeWidgetItem* c = folder->child(k);
            const bool match = all || c->text(0).contains(text, Qt::CaseInsensitive) || c->text(1).contains(text, Qt::CaseInsensitive);
            c->setHidden(!match);
            shown += match ? 1 : 0;
        }
        folder->setHidden(!all && shown == 0);
        if (!text.isEmpty() && shown > 0) {
            const QSignalBlocker quiet(m_tree);  // the filter opens a folder for as long as it lasts
            folder->setExpanded(true);
        } else if (text.isEmpty()) {
            const QSignalBlocker quiet(m_tree);
            folder->setExpanded(m_collapsed.count(folder->data(0, kIdRole).toString().toStdString()) == 0);
        }
    }
    updateButtons();
}

const MacroButton* CommandPanel::commandOf(const QTreeWidgetItem* item) const {
    if (item == nullptr || item->type() != CommandItem) return nullptr;
    const std::string id = item->data(0, kIdRole).toString().toStdString();
    const auto it = std::find_if(m_commands.begin(), m_commands.end(), [&](const MacroButton& b) { return b.id == id; });
    return it != m_commands.end() ? &*it : nullptr;
}

QTreeWidgetItem* CommandPanel::folderItem(const Id& id) const {
    for (int i = 0; i < m_tree->topLevelItemCount(); ++i) {
        if (m_tree->topLevelItem(i)->data(0, kIdRole).toString().toStdString() == id) return m_tree->topLevelItem(i);
    }
    return nullptr;
}

std::vector<Id> CommandPanel::selectedCommands() const {
    std::vector<Id> out;  // in the order they are shown
    for (int i = 0; i < m_tree->topLevelItemCount(); ++i) {
        const QTreeWidgetItem* folder = m_tree->topLevelItem(i);
        for (int k = 0; k < folder->childCount(); ++k) {
            if (folder->child(k)->type() == CommandItem && folder->child(k)->isSelected()) out.push_back(folder->child(k)->data(0, kIdRole).toString().toStdString());
        }
    }
    return out;
}

bool CommandPanel::select(const Id& id) {
    for (int i = 0; i < m_tree->topLevelItemCount(); ++i) {
        QTreeWidgetItem* folder = m_tree->topLevelItem(i);
        for (int k = -1; k < folder->childCount(); ++k) {
            QTreeWidgetItem* item = k < 0 ? folder : folder->child(k);
            if (item->data(0, kIdRole).toString().toStdString() != id) continue;
            m_tree->setCurrentItem(item);
            return true;
        }
    }
    return false;
}

void CommandPanel::updateButtons() {
    const QTreeWidgetItem* item = m_tree->currentItem();
    const auto selected = m_tree->selectedItems();
    const bool one = item != nullptr && item->isSelected() && selected.size() == 1;
    const bool runs = one && (item->type() == CommandItem || item->type() == MacroItem);
    m_run->setEnabled(runs && m_runner != nullptr && (item->type() == MacroItem || m_runner->applies(*commandOf(item))));
    m_edit->setEnabled(one && item->type() != MacroGroup);
    m_edit->setText(one && item->type() == FolderItem ? tr("Rename...") : tr("Edit..."));
    m_delete->setEnabled(!selected.isEmpty() && std::none_of(selected.begin(), selected.end(), [](const QTreeWidgetItem* i) { return i->type() == MacroGroup; }));
}

void CommandPanel::runCurrent() {
    const QTreeWidgetItem* item = m_tree->currentItem();
    if (item == nullptr || m_runner == nullptr) return;
    if (item->type() == MacroItem) {
        m_runner->runMacro(item->data(0, kIdRole).toString().toStdString(), false);
    } else if (const MacroButton* c = commandOf(item)) {
        if (m_runner->applies(*c)) m_runner->trigger(*c);
        else emit message(tr("\"%1\" belongs to another session.").arg(q(c->label)));
    }
}

void CommandPanel::newCommand() {
    MacroButton b;
    const QTreeWidgetItem* item = m_tree->currentItem();
    if (item != nullptr && item->type() == CommandItem) item = item->parent();
    if (item != nullptr && item->type() == FolderItem) b.folderId = item->data(0, kIdRole).toString().toStdString();
    if (const auto* macro = m_tree->currentItem(); macro != nullptr && macro->type() == MacroItem) {  // a command for this macro
        b.action = ButtonAction::RunMacro;
        b.macroId = macro->data(0, kIdRole).toString().toStdString();
        b.label = macro->text(0).toStdString();
    }
    emit editCommandRequested(b);
}

void CommandPanel::editCurrent() {
    const QTreeWidgetItem* item = m_tree->currentItem();
    if (item == nullptr) return;
    if (item->type() == FolderItem) renameFolder(item->data(0, kIdRole).toString().toStdString());
    else if (item->type() == MacroItem) emit editMacroRequested(item->data(0, kIdRole).toString().toStdString(), false);
    else if (const MacroButton* c = commandOf(item)) emit editCommandRequested(MacroButton(*c));
}

void CommandPanel::newFolder() {
    const auto name = askName(tr("New Folder"), QString());
    if (!name || m_manager == nullptr) return;
    if (const auto made = m_manager->createCommandFolder(name->toStdString()); !made.ok()) emit message(q(made.error().message));
}

void CommandPanel::renameFolder(const Id& id) {
    const QTreeWidgetItem* item = folderItem(id);
    if (item == nullptr || m_manager == nullptr) return;
    const auto name = askName(tr("Rename Folder"), item->text(0));
    if (!name) return;
    if (const auto done = m_manager->renameCommandFolder(id, name->toStdString()); !done.ok()) emit message(q(done.error().message));
}

void CommandPanel::moveFolder(const Id& id, int delta) {
    std::vector<Id> order;
    for (const auto& f : m_folders) order.push_back(f.id);
    const auto at = std::find(order.begin(), order.end(), id);
    const auto to = (at - order.begin()) + delta;
    if (at == order.end() || to < 0 || to >= static_cast<std::ptrdiff_t>(order.size())) return;
    std::iter_swap(at, order.begin() + to);
    if (const auto done = m_manager->orderCommandFolders(order); !done.ok()) emit message(q(done.error().message));
}

void CommandPanel::dropped(const std::vector<Id>& commands, const Id& folder, int index) {
    if (const auto done = m_manager->placeCommands(commands, folder, index); !done.ok()) emit message(q(done.error().message));
}

void CommandPanel::deleteCurrent() {
    if (m_manager == nullptr || !m_delete->isEnabled()) return;
    const QTreeWidgetItem* item = m_tree->currentItem();
    const auto commands = selectedCommands();
    if (!commands.empty()) {
        if (!confirm(tr("Delete %n command(s)?", nullptr, static_cast<int>(commands.size())))) return;
        for (const Id& id : commands) {
            if (const auto done = m_manager->deleteButton(id); !done.ok()) emit message(q(done.error().message));
        }
        return;
    }
    if (item == nullptr) return;
    const Id id = item->data(0, kIdRole).toString().toStdString();
    if (item->type() == MacroItem) {
        if (!confirm(tr("Delete the macro \"%1\" and the commands that run it?").arg(item->text(0)))) return;
        if (const auto done = m_manager->deleteMacro(id); !done.ok()) emit message(q(done.error().message));
    } else if (item->type() == FolderItem) {
        std::optional<Id> keepIn;
        const int n = item->childCount();
        if (n > 0) {
            const auto other = std::find_if(m_folders.begin(), m_folders.end(), [&](const CommandFolder& f) { return f.id != id; });
            const auto answer = askDeleteFolder(item->text(0), n, other != m_folders.end());
            if (answer == FolderAnswer::Cancel) return;
            if (answer == FolderAnswer::MoveCommands && other != m_folders.end()) keepIn = other->id;
        }
        if (const auto done = m_manager->deleteCommandFolder(id, keepIn); !done.ok()) emit message(q(done.error().message));
    }
}

void CommandPanel::fillMenu(QMenu* menu) {
    const QTreeWidgetItem* item = m_tree->currentItem();
    const auto commands = selectedCommands();
    if (item != nullptr && (item->type() == CommandItem || item->type() == MacroItem)) {
        menu->addAction(tr("Run"), this, &CommandPanel::runCurrent)->setEnabled(m_run->isEnabled());
        menu->addAction(tr("Run on Several Panes..."), this, [this] {
            const QTreeWidgetItem* i = m_tree->currentItem();
            if (i == nullptr || m_runner == nullptr) return;
            if (i->type() == MacroItem) m_runner->runMacro(i->data(0, kIdRole).toString().toStdString(), true);
            else if (const MacroButton* c = commandOf(i)) m_runner->triggerOnSeveral(*c);
        })->setEnabled(m_tree->selectedItems().size() == 1);
        menu->addSeparator();
    }
    menu->addAction(tr("New Command..."), this, &CommandPanel::newCommand);
    menu->addAction(tr("New Folder..."), this, &CommandPanel::newFolder);
    if (item == nullptr || item->type() == MacroGroup) return;
    menu->addSeparator();
    menu->addAction(m_edit->text(), this, &CommandPanel::editCurrent)->setEnabled(m_edit->isEnabled());
    menu->addAction(tr("Delete..."), this, &CommandPanel::deleteCurrent)->setEnabled(m_delete->isEnabled());
    if (!commands.empty()) {
        auto* move = menu->addMenu(tr("Move to"));
        for (const auto& f : m_folders) {
            move->addAction(q(f.name).replace(QLatin1Char('&'), QStringLiteral("&&")), this, [this, commands, id = f.id] { dropped(commands, id, -1); });
        }
    }
    if (item->type() == FolderItem) {
        const Id id = item->data(0, kIdRole).toString().toStdString();
        menu->addAction(tr("Move Up"), this, [this, id] { moveFolder(id, -1); })->setEnabled(!m_folders.empty() && m_folders.front().id != id);
        menu->addAction(tr("Move Down"), this, [this, id] { moveFolder(id, 1); })->setEnabled(!m_folders.empty() && m_folders.back().id != id);
        menu->addSeparator();
        auto* bar = menu->addAction(tr("Show as Button Bar"));
        bar->setCheckable(true);
        bar->setChecked(isBar && isBar(id));
        connect(bar, &QAction::triggered, this, [this, id](bool on) { emit barToggled(id, on); });
    }
}

}  // namespace st::ui
