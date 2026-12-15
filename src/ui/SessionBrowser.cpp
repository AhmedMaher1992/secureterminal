#include "ui/SessionBrowser.h"

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QElapsedTimer>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QStyle>
#include <QTimer>
#include <QTreeView>
#include <QVBoxLayout>
#include <functional>
#include <map>
#include <set>

#include "common/Logger.h"
#include "sessions/SessionManager.h"
#include "ui/BulkEditDialog.h"
#include "ui/SessionEditorDialog.h"

namespace st::ui {

using namespace st::sessions;

namespace {

QString q(const std::string& s) { return QString::fromUtf8(s.data(), static_cast<qsizetype>(s.size())); }
std::string u8(const QString& s) { return s.toUtf8().toStdString(); }

int countSessions(const QStandardItem* item) {
    int n = 0;
    for (int i = 0; i < item->rowCount(); ++i) {
        const QStandardItem* child = item->child(i);
        n += child->data(SessionTreeModel::KindRole).toInt() == static_cast<int>(SessionTreeModel::Kind::Session) ? 1 : countSessions(child);
    }
    return n;
}

int countFolders(const QStandardItem* item) {
    int n = 0;
    for (int i = 0; i < item->rowCount(); ++i) {
        const QStandardItem* child = item->child(i);
        if (child->data(SessionTreeModel::KindRole).toInt() == static_cast<int>(SessionTreeModel::Kind::Folder)) {
            n += 1 + countFolders(child);
        }
    }
    return n;
}

}  // namespace

// ------------------------------------------------------------------- model

SessionTreeModel::SessionTreeModel(QObject* parent) : QStandardItemModel(parent) { setColumnCount(1); }

void SessionTreeModel::load(const std::vector<Folder>& folders, const std::vector<SavedSession>& sessions) {
    clear();
    setColumnCount(1);
    QStyle* style = QApplication::style();
    const QIcon folderIcon = style->standardIcon(QStyle::SP_DirIcon);
    const QIcon sshIcon = style->standardIcon(QStyle::SP_ComputerIcon);
    const QIcon localIcon = style->standardIcon(QStyle::SP_DesktopIcon);

    std::map<Id, QStandardItem*> byId;
    std::vector<QStandardItem*> items;
    items.reserve(folders.size());
    for (const auto& f : folders) {
        auto* item = new QStandardItem(folderIcon, q(f.name));
        item->setEditable(false);
        item->setData(static_cast<int>(Kind::Folder), KindRole);
        item->setData(q(f.id), IdRole);
        byId[f.id] = item;
        items.push_back(item);
    }
    for (std::size_t i = 0; i < folders.size(); ++i) {
        QStandardItem* parent = invisibleRootItem();
        if (folders[i].parentId) {
            if (const auto it = byId.find(*folders[i].parentId); it != byId.end()) {
                parent = it->second;
            }
        }
        parent->appendRow(items[i]);
    }
    for (const auto& s : sessions) {
        auto* item = new QStandardItem(s.protocol == Protocol::LocalShell ? localIcon : sshIcon, q(s.name));
        item->setEditable(false);
        item->setData(static_cast<int>(Kind::Session), KindRole);
        item->setData(q(s.id), IdRole);
        item->setData(static_cast<int>(s.protocol), ProtocolRole);
        item->setData(s.favorite, FavoriteRole);
        item->setData(s.lastUsedAt ? QVariant::fromValue<qlonglong>(*s.lastUsedAt) : QVariant(), LastUsedRole);
        if (s.favorite) item->setText(QStringLiteral("★ ") + q(s.name));
        QString tip = s.protocol == Protocol::LocalShell ? QStringLiteral("Local shell")
                                                         : QStringLiteral("%1 (%2)").arg(q(endpointOf(s)), QString::fromLatin1(displayName(s.protocol)));
        if (isUnencrypted(s.protocol)) tip += tr(" - not encrypted");
        if (!s.description.empty()) {
            tip += QStringLiteral("\n") + q(s.description);
        }
        if (!s.enabled) {
            tip += QStringLiteral("\n(disabled)");
            item->setForeground(QBrush(Qt::gray));
        }
        item->setToolTip(tip);
        QStandardItem* parent = invisibleRootItem();
        if (s.folderId) {
            if (const auto it = byId.find(*s.folderId); it != byId.end()) {
                parent = it->second;
            }
        }
        parent->appendRow(item);
    }
}

std::optional<SessionTreeModel::Kind> SessionTreeModel::kindAt(const QModelIndex& index) const {
    if (!index.isValid()) return std::nullopt;
    return static_cast<Kind>(index.data(KindRole).toInt());
}

std::optional<Id> SessionTreeModel::idAt(const QModelIndex& index) const {
    if (!index.isValid()) return std::nullopt;
    return u8(index.data(IdRole).toString());
}

QModelIndex SessionTreeModel::indexOf(const Id& id) const {
    const auto hits = match(index(0, 0), IdRole, q(id), 1, Qt::MatchExactly | Qt::MatchRecursive);
    return hits.isEmpty() ? QModelIndex() : hits.first();
}

// ----------------------------------------------------------------- helpers

QString folderPath(const std::vector<Folder>& folders, const Id& id) {
    QStringList parts;
    std::optional<Id> current = id;
    for (std::size_t guard = 0; current && guard <= folders.size(); ++guard) {
        const auto it = std::find_if(folders.begin(), folders.end(), [&](const Folder& f) { return f.id == *current; });
        if (it == folders.end()) break;
        parts.prepend(q(it->name));
        current = it->parentId;
    }
    return parts.join(QStringLiteral(" / "));
}

std::optional<std::optional<Id>> pickFolder(QWidget* parent, const QString& title, const std::vector<Folder>& folders, const std::set<Id>& excluded,
                                            const std::optional<Id>& current) {
    QStringList labels{QObject::tr("(top level)")};
    std::vector<std::optional<Id>> ids{std::nullopt};
    for (const auto& f : folders) {
        if (excluded.contains(f.id)) continue;
        labels << folderPath(folders, f.id);
        ids.emplace_back(f.id);
    }
    int currentIndex = 0;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        if (ids[i] == current) currentIndex = static_cast<int>(i);
    }
    bool ok = false;
    const QString chosen = QInputDialog::getItem(parent, title, QObject::tr("Destination folder:"), labels, currentIndex, false, &ok);
    if (!ok) return std::nullopt;
    const int index = labels.indexOf(chosen);
    return index >= 0 ? std::optional<std::optional<Id>>(ids[static_cast<std::size_t>(index)]) : std::nullopt;
}

// ----------------------------------------------------------------- browser

SessionBrowser::SessionBrowser(SessionManager& manager, std::vector<st::shell::ShellInfo> shells, QWidget* parent)
    : QWidget(parent), m_manager(manager), m_shells(std::move(shells)) {
    m_model = new SessionTreeModel(this);
    m_view = new QTreeView(this);
    m_view->setModel(m_model);
    m_view->setHeaderHidden(true);
    m_view->setUniformRowHeights(true);  // keeps a tree with thousands of rows fast
    m_view->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_view->setSelectionMode(QAbstractItemView::ExtendedSelection);  // several sessions can be edited, moved and deleted at once
    m_view->setContextMenuPolicy(Qt::CustomContextMenu);

    m_filter = new QLineEdit(this);
    m_filter->setPlaceholderText(tr("Filter sessions..."));
    m_filter->setClearButtonEnabled(true);
    // Phase 13: names for UI Automation (a placeholder is not a name).
    m_view->setAccessibleName(tr("Saved sessions"));
    m_filter->setAccessibleName(tr("Filter sessions"));
    m_scope = new QComboBox(this);
    m_scope->setObjectName(QStringLiteral("sessionScope"));
    m_scope->setAccessibleName(tr("Sessions shown"));
    m_scope->addItem(tr("All sessions"), QStringLiteral("all"));
    m_scope->addItem(tr("Favorites"), QStringLiteral("favorites"));
    m_scope->addItem(tr("Recent (50)"), QStringLiteral("recent"));
    auto* searchRow = new QHBoxLayout;
    searchRow->addWidget(m_filter, 1);
    searchRow->addWidget(m_scope);

    auto* buttons = new QHBoxLayout;
    auto* sshButton = new QPushButton(tr("SSH"), this);
    sshButton->setToolTip(tr("New SSH session"));
    auto* localButton = new QPushButton(tr("Local"), this);
    localButton->setToolTip(tr("New local shell session"));
    auto* folderButton = new QPushButton(tr("Folder"), this);
    folderButton->setToolTip(tr("New folder"));
    auto* refreshButton = new QPushButton(tr("Refresh"), this);
    for (auto* b : {sshButton, localButton, folderButton, refreshButton}) {
        buttons->addWidget(b);
    }

    // Shown instead of the empty tree on a first start (Phase 12): rc1 showed an empty panel with no hint.
    m_emptyHint = new QLabel(this);
    m_emptyHint->setObjectName(QStringLiteral("sessionsEmptyHint"));
    m_emptyHint->setWordWrap(true);
    m_emptyHint->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    m_emptyHint->setTextFormat(Qt::RichText);
    m_emptyHint->setContentsMargins(8, 8, 8, 8);
    m_emptyHint->setText(tr("<p><b>No saved sessions yet.</b></p>"
                            "<p>Save a connection with <b>SSH</b> or <b>Local</b> below, or with <b>Sessions &gt; New SSH Session...</b> "
                            "(Telnet, serial and raw TCP are in the same menu).</p>"
                            "<p>Connect once without saving: <b>File &gt; Quick Connect...</b></p>"
                            "<p>Hosts from <tt>~/.ssh/config</tt>: <b>Sessions &gt; Import OpenSSH Configuration...</b></p>"));
    m_emptyHint->hide();

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(2, 2, 2, 2);
    layout->addLayout(searchRow);
    layout->addWidget(m_view, 1);
    layout->addWidget(m_emptyHint, 1);
    layout->addLayout(buttons);

    connect(sshButton, &QPushButton::clicked, this, [this] { newSession(Protocol::Ssh); });
    connect(localButton, &QPushButton::clicked, this, [this] { newSession(Protocol::LocalShell); });
    connect(folderButton, &QPushButton::clicked, this, &SessionBrowser::newFolder);
    connect(refreshButton, &QPushButton::clicked, this, &SessionBrowser::reload);
    connect(m_filter, &QLineEdit::textChanged, this, &SessionBrowser::filterChanged);
    connect(m_scope, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { applyFilter(m_filter->text()); });
    connect(m_view, &QTreeView::customContextMenuRequested, this, &SessionBrowser::showContextMenu);
    connect(m_view, &QTreeView::activated, this, [this](const QModelIndex&) { connectSelected(); });
    connect(m_view, &QTreeView::doubleClicked, this, [this](const QModelIndex& i) {
        if (m_model->kindAt(i) == SessionTreeModel::Kind::Session) connectSelected();
    });

    auto addKey = [this](const QKeySequence& key, void (SessionBrowser::*slot)()) {
        auto* a = new QAction(this);
        a->setShortcut(key);
        a->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        connect(a, &QAction::triggered, this, slot);
        addAction(a);
    };
    addKey(Qt::Key_F2, &SessionBrowser::renameSelected);
    addKey(Qt::Key_Delete, &SessionBrowser::deleteSelected);

    // Changes made anywhere (editor, other windows of the application) refresh the tree once per event-loop turn.
    m_observer = m_manager.addObserver([this](const Change& c) {
        if ((c.kind != Change::Kind::Sessions && c.kind != Change::Kind::Folders) || m_reloadPending) return;
        m_reloadPending = true;
        QTimer::singleShot(0, this, [this] {
            m_reloadPending = false;
            reload();
        });
    });
    reload();
    m_view->expandAll();
}

SessionBrowser::~SessionBrowser() { m_manager.removeObserver(m_observer); }

void SessionBrowser::report(const QString& title, const std::string& message) {
    QMessageBox::warning(this, title, q(message));
    emit statusMessage(q(message));
}

void SessionBrowser::reload() {
    QElapsedTimer timer;
    timer.start();
    auto folders = m_manager.listFolders();
    auto sessions = m_manager.listSessions();
    if (!folders.ok() || !sessions.ok()) {
        const std::string message = !folders.ok() ? folders.error().message : sessions.error().message;
        emit statusMessage(tr("Cannot load saved sessions: %1").arg(q(message)));
        return;
    }
    // Remember which folders are expanded and what is selected.
    std::set<Id> expanded;
    std::function<void(const QModelIndex&)> collect = [&](const QModelIndex& parent) {
        for (int r = 0; r < m_model->rowCount(parent); ++r) {
            const QModelIndex i = m_model->index(r, 0, parent);
            if (m_model->kindAt(i) == SessionTreeModel::Kind::Folder) {
                if (m_view->isExpanded(i)) expanded.insert(*m_model->idAt(i));
                collect(i);
            }
        }
    };
    collect(QModelIndex());
    const auto selected = m_model->idAt(m_view->currentIndex());
    const bool first = m_folders.empty() && m_model->rowCount() == 0;

    m_folders = std::move(folders.value());
    m_recentIds.clear();
    std::vector<const SavedSession*> recent;
    recent.reserve(sessions.value().size());
    for (const auto& session : sessions.value()) if (session.lastUsedAt) recent.push_back(&session);
    std::stable_sort(recent.begin(), recent.end(), [](const SavedSession* a, const SavedSession* b) {
        return a->lastUsedAt.value_or(0) > b->lastUsedAt.value_or(0);
    });
    for (std::size_t n = 0; n < std::min<std::size_t>(50, recent.size()); ++n) m_recentIds.insert(recent[n]->id);
    m_model->load(m_folders, sessions.value());
    const bool empty = m_folders.empty() && sessions.value().empty();
    m_view->setVisible(!empty);
    m_emptyHint->setVisible(empty);
    if (first) {
        m_view->expandAll();
    } else {
        for (const Id& id : expanded) {
            if (const QModelIndex i = m_model->indexOf(id); i.isValid()) m_view->expand(i);
        }
    }
    if (selected) {
        if (const QModelIndex i = m_model->indexOf(*selected); i.isValid()) m_view->setCurrentIndex(i);
    }
    if (!m_filter->text().isEmpty() || m_scope->currentIndex() != 0) {
        applyFilter(m_filter->text());
    }
    m_lastLoadMs = timer.elapsed();
    ST_DEBUG("ui", "session tree loaded: {} folders, {} sessions in {} ms", m_folders.size(), sessions.value().size(), m_lastLoadMs);
}

void SessionBrowser::filterChanged(const QString& text) { applyFilter(text); }

void SessionBrowser::applyFilter(const QString& text) {
    const QString scope = m_scope ? m_scope->currentData().toString() : QStringLiteral("all");
    std::function<bool(const QModelIndex&)> apply = [&](const QModelIndex& parent) {
        bool any = false;
        for (int r = 0; r < m_model->rowCount(parent); ++r) {
            const QModelIndex i = m_model->index(r, 0, parent);
            bool visible = text.isEmpty() || i.data(Qt::DisplayRole).toString().contains(text, Qt::CaseInsensitive);
            if (m_model->kindAt(i) == SessionTreeModel::Kind::Folder) {
                const bool childVisible = apply(i);
                visible = scope == QLatin1String("all") ? (visible || childVisible) : childVisible;
                if (childVisible && !text.isEmpty()) m_view->expand(i);
            } else if (m_model->kindAt(i) == SessionTreeModel::Kind::Session) {
                const Id id = *m_model->idAt(i);
                if (scope == QLatin1String("favorites")) visible = visible && i.data(SessionTreeModel::FavoriteRole).toBool();
                else if (scope == QLatin1String("recent")) visible = visible && m_recentIds.contains(id);
            }
            m_view->setRowHidden(r, parent, !visible);
            any = any || visible;
        }
        return any;
    };
    apply(QModelIndex());
}

void SessionBrowser::toggleFavoriteSelected() {
    const QModelIndex i = m_view->currentIndex();
    if (m_model->kindAt(i) != SessionTreeModel::Kind::Session) return;
    auto session = m_manager.getSession(*m_model->idAt(i));
    if (!session.ok()) { report(tr("Favorite"), session.error().message); reload(); return; }
    auto edited = session.value();
    edited.favorite = !edited.favorite;
    if (auto status = m_manager.updateSession(std::move(edited)); !status.ok()) report(tr("Favorite"), status.error().message);
    reload();
}

bool SessionBrowser::selectedOpensAtStart() const {
    const QModelIndex i = m_view->currentIndex();
    const auto id = m_model->idAt(i);
    const auto items = m_manager.autoStart();
    if (!id || !items.ok()) return false;
    const auto kind = m_model->kindAt(i) == SessionTreeModel::Kind::Folder ? st::sessions::AutoStartItem::Kind::Folder : st::sessions::AutoStartItem::Kind::Session;
    return std::find(items.value().begin(), items.value().end(), st::sessions::AutoStartItem{kind, *id}) != items.value().end();
}

void SessionBrowser::setSelectedOpensAtStart(bool on) {
    const QModelIndex i = m_view->currentIndex();
    const auto id = m_model->idAt(i);
    auto items = m_manager.autoStart();
    if (!id || !items.ok()) return;
    const auto kind = m_model->kindAt(i) == SessionTreeModel::Kind::Folder ? st::sessions::AutoStartItem::Kind::Folder : st::sessions::AutoStartItem::Kind::Session;
    auto list = items.value();
    std::erase(list, st::sessions::AutoStartItem{kind, *id});
    if (on) list.push_back({kind, *id});
    if (const auto status = m_manager.setAutoStart(list); !status.ok()) {
        report(tr("Connect at Start"), status.error().message);
        return;
    }
    emit statusMessage(on ? tr("\"%1\" opens when SecureTerminal starts.").arg(i.data().toString()) : tr("\"%1\" no longer opens at start.").arg(i.data().toString()));
}

std::optional<Id> SessionBrowser::currentFolderForNewItems() const {
    const QModelIndex i = m_view->currentIndex();
    if (!i.isValid()) return std::nullopt;
    if (m_model->kindAt(i) == SessionTreeModel::Kind::Folder) return m_model->idAt(i);
    const QModelIndex parent = i.parent();
    return parent.isValid() ? m_model->idAt(parent) : std::nullopt;
}

void SessionBrowser::newSession(Protocol protocol) {
    SavedSession s;
    if (auto defaults = m_manager.defaultSession(); defaults.ok()) s = std::move(defaults.value());
    if (protocol != Protocol::Ssh) s.credentialSetId.reset();  // never by default a password over an unencrypted connection
    s.protocol = protocol;
    s.folderId = currentFolderForNewItems();
    s.name = protocol == Protocol::LocalShell ? u8(tr("New local session")) : u8(tr("New %1 session").arg(QString::fromLatin1(displayName(protocol))));
    SessionEditorDialog dialog(m_manager, s, true, m_shells, this);
    if (dialog.exec() == QDialog::Accepted) {
        reload();
        if (const QModelIndex i = m_model->indexOf(dialog.savedId()); i.isValid()) {
            m_view->setCurrentIndex(i);
        }
        emit statusMessage(tr("Session saved."));
    }
}

void SessionBrowser::newFolder() {
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("New Folder"), tr("Folder name:"), QLineEdit::Normal, QString(), &ok);
    if (!ok) return;
    const auto parent = currentFolderForNewItems();
    auto created = m_manager.createFolder(u8(name), parent);
    if (!created.ok()) {
        report(tr("New Folder"), created.error().message);
        return;
    }
    reload();
    if (parent) {
        if (const QModelIndex p = m_model->indexOf(*parent); p.isValid()) m_view->expand(p);
    }
    if (const QModelIndex i = m_model->indexOf(created.value().id); i.isValid()) m_view->setCurrentIndex(i);
}

void SessionBrowser::connectSelected() {
    const QModelIndex i = m_view->currentIndex();
    if (m_model->kindAt(i) == SessionTreeModel::Kind::Session) {
        emit connectRequested(q(*m_model->idAt(i)));
    }
}

bool SessionBrowser::selectedIsSsh() const {
    const QModelIndex i = m_view->currentIndex();
    return m_model->kindAt(i) == SessionTreeModel::Kind::Session && i.data(SessionTreeModel::ProtocolRole).toInt() == static_cast<int>(Protocol::Ssh);
}

void SessionBrowser::openForwardingForSelected() {
    if (selectedIsSsh()) {
        emit forwardingRequested(q(*m_model->idAt(m_view->currentIndex())));
    }
}

void SessionBrowser::openSftpForSelected() {
    if (selectedIsSsh()) {
        emit sftpRequested(q(*m_model->idAt(m_view->currentIndex())));
    }
}

void SessionBrowser::openSelectedIn(int mode) {
    const QModelIndex i = m_view->currentIndex();
    if (m_model->kindAt(i) == SessionTreeModel::Kind::Session) {
        emit openRequested(q(*m_model->idAt(i)), mode);
    }
}

void SessionBrowser::editSelected() {
    const QModelIndex i = m_view->currentIndex();
    const auto kind = m_model->kindAt(i);
    if (!kind) return;
    if (*kind == SessionTreeModel::Kind::Folder) {
        renameSelected();
        return;
    }
    auto session = m_manager.getSession(*m_model->idAt(i));
    if (!session.ok()) {
        report(tr("Edit Session"), session.error().message);
        reload();
        return;
    }
    SessionEditorDialog dialog(m_manager, session.value(), false, m_shells, this);
    if (dialog.exec() == QDialog::Accepted) {
        reload();
        emit statusMessage(tr("Session saved. A connection that is already open keeps its previous settings."));
    }
}

void SessionBrowser::renameSelected() {
    const QModelIndex i = m_view->currentIndex();
    const auto kind = m_model->kindAt(i);
    if (!kind) return;
    const Id id = *m_model->idAt(i);
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("Rename"), tr("New name:"), QLineEdit::Normal, nameAt(i), &ok);
    if (!ok) return;
    if (*kind == SessionTreeModel::Kind::Folder) {
        if (auto st = m_manager.renameFolder(id, u8(name)); !st.ok()) report(tr("Rename"), st.error().message);
    } else {
        auto session = m_manager.getSession(id);
        if (!session.ok()) {
            report(tr("Rename"), session.error().message);
            return;
        }
        SavedSession edited = session.value();
        edited.name = u8(name);
        if (auto st = m_manager.updateSession(edited); !st.ok()) report(tr("Rename"), st.error().message);
    }
    reload();
}

void SessionBrowser::duplicateSelected() {
    const QModelIndex i = m_view->currentIndex();
    if (m_model->kindAt(i) != SessionTreeModel::Kind::Session) return;
    auto copy = m_manager.duplicateSession(*m_model->idAt(i));
    if (!copy.ok()) {
        report(tr("Duplicate"), copy.error().message);
        return;
    }
    reload();
    if (const QModelIndex c = m_model->indexOf(copy.value().id); c.isValid()) m_view->setCurrentIndex(c);
}

void SessionBrowser::moveSelected() {
    if (const auto rows = m_view->selectionModel()->selectedRows(); rows.size() > 1) {
        if (std::any_of(rows.begin(), rows.end(), [this](const QModelIndex& r) { return m_model->kindAt(r) == SessionTreeModel::Kind::Folder; })) {
            emit statusMessage(tr("Select only sessions to move several at once."));
            return;
        }
        moveSeveral(selectedSessions());
        return;
    }
    const QModelIndex i = m_view->currentIndex();
    const auto kind = m_model->kindAt(i);
    if (!kind) return;
    const Id id = *m_model->idAt(i);
    std::set<Id> excluded;
    std::optional<Id> current;
    if (*kind == SessionTreeModel::Kind::Folder) {
        // A folder cannot go into itself or any of its own sub-folders.
        std::function<void(const Id&)> addSubtree = [&](const Id& f) {
            excluded.insert(f);
            for (const auto& other : m_folders) {
                if (other.parentId == f) addSubtree(other.id);
            }
        };
        addSubtree(id);
        const auto it = std::find_if(m_folders.begin(), m_folders.end(), [&](const Folder& f) { return f.id == id; });
        if (it != m_folders.end()) current = it->parentId;
    } else {
        current = currentFolderForNewItems();
    }
    const auto destination = pickFolder(this, tr("Move"), m_folders, excluded, current);
    if (!destination) return;
    const Status st = *kind == SessionTreeModel::Kind::Folder ? m_manager.moveFolder(id, *destination) : m_manager.moveSession(id, *destination);
    if (!st.ok()) report(tr("Move"), st.error().message);
    reload();
    if (const QModelIndex moved = m_model->indexOf(id); moved.isValid()) m_view->setCurrentIndex(moved);
}

QString SessionBrowser::nameAt(const QModelIndex& index) const {
    const QString text = index.data(Qt::DisplayRole).toString();
    return index.data(SessionTreeModel::FavoriteRole).toBool() ? text.mid(2) : text;  // "★ " (SessionTreeModel::load)
}

std::vector<Id> SessionBrowser::selectedSessions() const {
    std::vector<Id> out;
    const auto* selection = m_view->selectionModel();
    std::function<void(const QModelIndex&, bool)> visit = [&](const QModelIndex& parent, bool all) {
        for (int r = 0; r < m_model->rowCount(parent); ++r) {
            const QModelIndex i = m_model->index(r, 0, parent);
            const bool chosen = all || selection->isSelected(i);
            if (m_model->kindAt(i) == SessionTreeModel::Kind::Folder) visit(i, chosen);
            else if (chosen) out.push_back(*m_model->idAt(i));
        }
    };
    visit({}, false);
    return out;
}

void SessionBrowser::editSeveralSelected() {
    std::vector<SavedSession> sessions;
    for (const Id& id : selectedSessions()) {
        if (auto s = m_manager.getSession(id); s.ok()) sessions.push_back(std::move(s.value()));
    }
    if (sessions.empty()) {
        emit statusMessage(tr("Select the sessions, or a folder with sessions, first."));
        return;
    }
    BulkEditDialog dialog(m_manager, std::move(sessions), this);
    if (dialog.exec() == QDialog::Accepted) {
        reload();
        emit statusMessage(tr("%n session(s) changed. Sessions > Undo Change to Several Sessions takes it back.", nullptr, dialog.changedSessions()));
    }
}

void SessionBrowser::undoEditSeveral() {
    const int n = m_manager.undoableSessions();
    if (const auto status = m_manager.undoUpdateSessions(); !status.ok()) {
        report(tr("Undo Change to Several Sessions"), status.error().message);
        return;
    }
    reload();
    emit statusMessage(tr("%n session(s) are as they were before.", nullptr, n));
}

void SessionBrowser::editDefaultSession() {
    auto values = m_manager.defaultSession();
    SavedSession s = values.ok() ? std::move(values.value()) : SavedSession{};
    s.protocol = Protocol::Ssh;
    SessionEditorDialog dialog(m_manager, s, true, m_shells, this, SessionEditorDialog::Purpose::Defaults);
    if (dialog.exec() == QDialog::Accepted) emit statusMessage(tr("Saved. New sessions start with these values."));
}

void SessionBrowser::deleteSeveral(const std::vector<Id>& sessions) {
    QMessageBox box(QMessageBox::Warning, tr("Delete sessions"),
                    tr("Delete %n session(s)?\n\nTheir saved passwords and passphrases will be removed from the Windows credential store. "
                       "Connections that are already open are not affected.", nullptr, static_cast<int>(sessions.size())),
                    QMessageBox::NoButton, this);
    QPushButton* del = box.addButton(tr("Delete"), QMessageBox::DestructiveRole);
    QPushButton* cancel = box.addButton(tr("Keep"), QMessageBox::RejectRole);
    box.setDefaultButton(cancel);
    box.setEscapeButton(cancel);
    box.exec();
    if (box.clickedButton() != del) return;
    for (const Id& id : sessions) {
        if (auto st = m_manager.deleteSession(id); !st.ok()) {
            report(tr("Delete"), st.error().message);
            break;
        }
    }
    reload();
}

void SessionBrowser::moveSeveral(const std::vector<Id>& sessions) {
    const auto destination = pickFolder(this, tr("Move"), m_folders, {}, currentFolderForNewItems());
    if (!destination) return;
    for (const Id& id : sessions) {
        if (auto st = m_manager.moveSession(id, *destination); !st.ok()) {
            report(tr("Move"), st.error().message);
            break;
        }
    }
    reload();
}

void SessionBrowser::deleteSelected() {
    if (const auto rows = m_view->selectionModel()->selectedRows(); rows.size() > 1) {
        // Folders are deleted one by one: each asks what happens to its contents.
        if (std::any_of(rows.begin(), rows.end(), [this](const QModelIndex& r) { return m_model->kindAt(r) == SessionTreeModel::Kind::Folder; })) {
            emit statusMessage(tr("Select only sessions to delete several at once."));
            return;
        }
        deleteSeveral(selectedSessions());
        return;
    }
    const QModelIndex i = m_view->currentIndex();
    const auto kind = m_model->kindAt(i);
    if (!kind) return;
    const Id id = *m_model->idAt(i);
    const QString name = nameAt(i);
    if (*kind == SessionTreeModel::Kind::Session) {
        QMessageBox box(QMessageBox::Warning, tr("Delete session"),
                        tr("Delete the session '%1'?\n\nIts saved password or passphrase will be removed from the Windows credential store. "
                           "Connections that are already open are not affected.")
                            .arg(name),
                        QMessageBox::NoButton, this);
        QPushButton* del = box.addButton(tr("Delete"), QMessageBox::DestructiveRole);
        QPushButton* cancel = box.addButton(tr("Keep"), QMessageBox::RejectRole);
        box.setDefaultButton(cancel);
        box.setEscapeButton(cancel);
        box.exec();
        if (box.clickedButton() != del) return;
        if (auto st = m_manager.deleteSession(id); !st.ok()) report(tr("Delete"), st.error().message);
    } else {
        const QStandardItem* item = m_model->itemFromIndex(i);
        const int sessions = countSessions(item);
        const int folders = countFolders(item);
        QMessageBox box(QMessageBox::Warning, tr("Delete folder"), QString(), QMessageBox::NoButton, this);
        QPushButton* cancel = box.addButton(tr("Keep"), QMessageBox::RejectRole);
        QPushButton* moveUp = nullptr;
        QPushButton* deleteAll = nullptr;
        if (sessions + folders == 0) {
            box.setText(tr("Delete the empty folder '%1'?").arg(name));
            deleteAll = box.addButton(tr("Delete"), QMessageBox::DestructiveRole);
        } else {
            box.setText(tr("The folder '%1' contains %2 session(s) and %3 sub-folder(s).\n\n"
                           "Move its contents up one level, or delete everything in it (including saved passwords of those sessions)?")
                            .arg(name)
                            .arg(sessions)
                            .arg(folders));
            moveUp = box.addButton(tr("Move contents up"), QMessageBox::ActionRole);
            deleteAll = box.addButton(tr("Delete folder and contents"), QMessageBox::DestructiveRole);
        }
        box.setDefaultButton(cancel);
        box.setEscapeButton(cancel);
        box.exec();
        const auto* clicked = box.clickedButton();
        if (clicked == cancel || clicked == nullptr) return;
        const auto mode = clicked == moveUp ? FolderDeleteMode::MoveContentsToParent : FolderDeleteMode::DeleteContents;
        if (auto st = m_manager.deleteFolder(id, mode); !st.ok()) report(tr("Delete"), st.error().message);
    }
    reload();
}

void SessionBrowser::showContextMenu(const QPoint& pos) {
    const QModelIndex i = m_view->indexAt(pos);
    if (i.isValid() && !m_view->selectionModel()->isSelected(i)) m_view->setCurrentIndex(i);  // a click into a selection keeps it
    QMenu menu(this);
    fillContextMenu(&menu, i);
    menu.exec(m_view->viewport()->mapToGlobal(pos));
}

void SessionBrowser::fillContextMenu(QMenu* target, const QModelIndex& i) {
    QMenu& menu = *target;
    const auto kind = m_model->kindAt(i);
    if (kind && m_view->selectionModel()->selectedRows().size() > 1) {
        menu.addAction(tr("Edit Several Sessions..."), this, &SessionBrowser::editSeveralSelected)->setEnabled(!selectedSessions().empty());
        menu.addAction(tr("Move to..."), this, &SessionBrowser::moveSelected);
        menu.addAction(tr("Delete\tDel"), this, &SessionBrowser::deleteSelected);
        return;
    }
    if (kind == SessionTreeModel::Kind::Session) {
        menu.addAction(tr("Open"), this, &SessionBrowser::connectSelected);
        menu.addAction(tr("Open in Current Pane"), this, [this] { openSelectedIn(1); });
        menu.addAction(tr("Open in New Pane"), this, [this] { openSelectedIn(2); });
        if (selectedIsSsh()) {  // never offered for local-shell sessions
#ifdef ST_HAVE_SSH
            menu.addAction(tr("Open SFTP"), this, &SessionBrowser::openSftpForSelected);
            menu.addAction(tr("Port Forwarding..."), this, &SessionBrowser::openForwardingForSelected);
#endif
        }
        menu.addSeparator();
        menu.addAction(tr("Edit..."), this, &SessionBrowser::editSelected);
        menu.addAction(tr("Duplicate"), this, &SessionBrowser::duplicateSelected);
        menu.addAction(i.data(SessionTreeModel::FavoriteRole).toBool() ? tr("Remove from Favorites") : tr("Add to Favorites"),
                       this, &SessionBrowser::toggleFavoriteSelected);
    }
    if (kind) {
        QAction* atStart = menu.addAction(tr("Connect at Start"));
        atStart->setCheckable(true);
        atStart->setChecked(selectedOpensAtStart());
        connect(atStart, &QAction::triggered, this, &SessionBrowser::setSelectedOpensAtStart);
        if (kind == SessionTreeModel::Kind::Folder) {
            menu.addAction(tr("Edit Several Sessions..."), this, &SessionBrowser::editSeveralSelected)->setEnabled(!selectedSessions().empty());
        }
        menu.addAction(tr("Rename\tF2"), this, &SessionBrowser::renameSelected);
        menu.addAction(tr("Move to..."), this, &SessionBrowser::moveSelected);
        menu.addAction(tr("Delete\tDel"), this, &SessionBrowser::deleteSelected);
        menu.addSeparator();
    }
    menu.addAction(tr("New SSH session..."), this, [this] { newSession(Protocol::Ssh); });
    menu.addAction(tr("New local shell session..."), this, [this] { newSession(Protocol::LocalShell); });
    menu.addAction(tr("New Telnet session..."), this, [this] { newSession(Protocol::Telnet); });
    menu.addAction(tr("New serial session..."), this, [this] { newSession(Protocol::Serial); });
    menu.addAction(tr("New raw TCP session..."), this, [this] { newSession(Protocol::RawTcp); });
    menu.addAction(tr("New folder..."), this, &SessionBrowser::newFolder);
    menu.addSeparator();
    menu.addAction(tr("Refresh"), this, &SessionBrowser::reload);
}

}  // namespace st::ui
