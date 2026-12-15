#include "ui/ActiveSessionsPanel.h"

#include <QHBoxLayout>
#include <QHeaderView>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QSet>
#include <QSortFilterProxyModel>
#include <QTableView>
#include <QVBoxLayout>
#include <algorithm>
#include <map>

#include "ui/WorkspaceController.h"

namespace st::ui {

using namespace st::workspace;

QString durationText(qint64 seconds) {
    if (seconds < 0) return {};
    const qint64 days = seconds / 86400;
    const QString clock = QStringLiteral("%1:%2").arg(seconds / 3600 % 24).arg(seconds / 60 % 60, 2, 10, QLatin1Char('0'));
    if (days > 0) return ActiveSessionsPanel::tr("%1 d %2").arg(days).arg(clock);
    return QStringLiteral("%1:%2").arg(clock).arg(seconds % 60, 2, 10, QLatin1Char('0'));
}

// ----------------------------------------------------------------------------------------------------- model

int ActiveSessionsModel::rowCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : static_cast<int>(m_rows.size()); }
int ActiveSessionsModel::columnCount(const QModelIndex& parent) const { return parent.isValid() ? 0 : kColumns; }

QVariant ActiveSessionsModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole) return {};
    switch (section) {
        case Name: return tr("Session");
        case Target: return tr("Target");
        case State: return tr("State");
        case Duration: return tr("Connected for");
        case NotUploaded: return tr("Not uploaded");
        case WindowColumn: return tr("Window");
        default: return {};
    }
}

QVariant ActiveSessionsModel::data(const QModelIndex& index, int role) const {
    if (!index.isValid() || index.row() >= static_cast<int>(m_rows.size())) return {};
    const ActiveSessionRow& r = m_rows[static_cast<std::size_t>(index.row())];
    if (role == kSortRole) {
        if (index.column() == Duration) return r.seconds;
        if (index.column() == NotUploaded) return r.notUploaded;
        if (index.column() == WindowColumn) return r.window;
        return data(index, Qt::DisplayRole);
    }
    if (role == Qt::ToolTipRole && index.column() == NotUploaded && r.notUploaded > 0) {
        return tr("%n edited file(s) of this session were not uploaded yet.", nullptr, r.notUploaded);
    }
    if (role == Qt::ToolTipRole && index.column() <= Target) return data(index, Qt::DisplayRole);
    if (role != Qt::DisplayRole) return {};
    switch (index.column()) {
        case Name: return r.name;
        case Target: return r.target;
        case State: return r.locked ? tr("%1, locked").arg(QString::fromLatin1(toString(r.status))) : QString::fromLatin1(toString(r.status));
        case Duration: return durationText(r.seconds);
        case NotUploaded: return r.notUploaded > 0 ? QString::number(r.notUploaded) : QString();
        case WindowColumn: return QString::number(r.window);
        default: return {};
    }
}

void ActiveSessionsModel::setRows(std::vector<ActiveSessionRow> rows) {
    const bool same = rows.size() == m_rows.size() &&
                      std::equal(rows.begin(), rows.end(), m_rows.begin(), [](const auto& a, const auto& b) { return a.pane == b.pane; });
    if (!same) {
        // Rows are removed and added one by one, so a selection survives what happens to other panes.
        for (int i = static_cast<int>(m_rows.size()) - 1; i >= 0; --i) {
            const PaneId pane = m_rows[static_cast<std::size_t>(i)].pane;
            if (std::none_of(rows.begin(), rows.end(), [pane](const auto& r) { return r.pane == pane; })) {
                beginRemoveRows({}, i, i);
                m_rows.erase(m_rows.begin() + i);
                endRemoveRows();
            }
        }
        for (std::size_t i = 0; i < rows.size(); ++i) {
            if (i < m_rows.size() && m_rows[i].pane == rows[i].pane) continue;
            const auto there = std::find_if(m_rows.begin(), m_rows.end(), [&](const auto& r) { return r.pane == rows[i].pane; });
            if (there != m_rows.end()) {  // moved (a pane that went to another tab or window)
                const int from = static_cast<int>(there - m_rows.begin());
                beginMoveRows({}, from, from, {}, static_cast<int>(i));
                ActiveSessionRow moved = std::move(*there);
                m_rows.erase(there);
                m_rows.insert(m_rows.begin() + static_cast<std::ptrdiff_t>(i), std::move(moved));
                endMoveRows();
            } else {
                beginInsertRows({}, static_cast<int>(i), static_cast<int>(i));
                m_rows.insert(m_rows.begin() + static_cast<std::ptrdiff_t>(i), rows[i]);
                endInsertRows();
            }
        }
    }
    int first = -1, last = -1;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (rows[i] == m_rows[i]) continue;
        m_rows[i] = std::move(rows[i]);
        if (first < 0) first = static_cast<int>(i);
        last = static_cast<int>(i);
    }
    if (first >= 0) emit dataChanged(index(first, 0), index(last, kColumns - 1));
}

// ----------------------------------------------------------------------------------------------------- panel

ActiveSessionsPanel::ActiveSessionsPanel(WorkspaceController& controller, std::function<int(const std::string&)> notUploaded, QWidget* parent)
    : QWidget(parent), m_controller(controller), m_notUploaded(std::move(notUploaded)) {
    m_model = new ActiveSessionsModel(this);
    m_proxy = new QSortFilterProxyModel(this);
    m_proxy->setSourceModel(m_model);
    m_proxy->setSortRole(ActiveSessionsModel::kSortRole);
    m_proxy->setFilterKeyColumn(-1);  // any column
    m_proxy->setFilterCaseSensitivity(Qt::CaseInsensitive);
    m_proxy->setSortCaseSensitivity(Qt::CaseInsensitive);

    m_filter = new QLineEdit(this);
    m_filter->setPlaceholderText(tr("Filter active sessions..."));
    m_filter->setAccessibleName(tr("Filter active sessions"));
    m_filter->setClearButtonEnabled(true);
    m_view = new QTableView(this);
    m_view->setObjectName(QStringLiteral("activeSessions"));
    m_view->setAccessibleName(tr("Active sessions"));
    m_view->setModel(m_proxy);
    m_view->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_view->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_view->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_view->setTabKeyNavigation(false);
    m_view->setShowGrid(false);
    m_view->setWordWrap(false);
    m_view->verticalHeader()->hide();
    m_view->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    m_view->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    m_view->horizontalHeader()->setStretchLastSection(true);
    const int em = fontMetrics().horizontalAdvance(QLatin1Char('x'));
    for (const auto& [column, width] : std::map<int, int>{{ActiveSessionsModel::Name, 26}, {ActiveSessionsModel::Target, 28}, {ActiveSessionsModel::State, 16},
                                                          {ActiveSessionsModel::Duration, 15}, {ActiveSessionsModel::NotUploaded, 13}}) {
        m_view->setColumnWidth(column, std::max(width * em, m_view->horizontalHeader()->sectionSizeHint(column) + 3 * em));  // the whole heading
    }
    m_view->setSortingEnabled(true);
    m_view->sortByColumn(-1, Qt::AscendingOrder);  // the order of windows and tabs until a heading is clicked
    m_view->setContextMenuPolicy(Qt::CustomContextMenu);

    const auto button = [this](const QString& text, const QString& tip) {
        auto* b = new QPushButton(text, this);
        b->setToolTip(tip);
        return b;
    };
    m_show = button(tr("Show"), tr("Bring the session to the front"));
    m_disconnect = button(tr("Disconnect"), tr("End the connection and keep the pane"));
    m_reconnect = button(tr("Reconnect"), tr("Connect again in the same pane"));
    m_close = button(tr("Close"), tr("Close the pane"));
    m_lock = button(tr("Lock..."), tr("Refuse input until a password is entered"));
    auto* buttons = new QHBoxLayout;
    for (auto* b : {m_show, m_disconnect, m_reconnect, m_close, m_lock}) buttons->addWidget(b);
    buttons->addStretch();
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(2, 2, 2, 2);
    layout->addWidget(m_filter);
    layout->addWidget(m_view, 1);
    layout->addLayout(buttons);

    connect(m_filter, &QLineEdit::textChanged, m_proxy, &QSortFilterProxyModel::setFilterFixedString);
    connect(m_view, &QTableView::activated, this, [this](const QModelIndex& i) {
        emit showPane(m_model->rows()[static_cast<std::size_t>(m_proxy->mapToSource(i).row())].pane);
    });
    connect(m_view, &QTableView::customContextMenuRequested, this, [this](const QPoint& pos) {
        if (!m_view->indexAt(pos).isValid()) return;
        QMenu menu(this);
        fillMenu(&menu);
        menu.exec(m_view->viewport()->mapToGlobal(pos));
    });
    connect(m_view->selectionModel(), &QItemSelectionModel::selectionChanged, this, &ActiveSessionsPanel::updateButtons);
    connect(m_show, &QPushButton::clicked, this, &ActiveSessionsPanel::showFirstSelected);
    connect(m_disconnect, &QPushButton::clicked, this, &ActiveSessionsPanel::disconnectSelected);
    connect(m_reconnect, &QPushButton::clicked, this, &ActiveSessionsPanel::reconnectSelected);
    connect(m_close, &QPushButton::clicked, this, &ActiveSessionsPanel::closeSelected);
    connect(m_lock, &QPushButton::clicked, this, &ActiveSessionsPanel::lockSelected);

    // Many changes at once (a snapshot that opens) are one refresh.
    m_soon.setSingleShot(true);
    m_soon.setInterval(0);
    connect(&m_soon, &QTimer::timeout, this, &ActiveSessionsPanel::refresh);
    const auto soon = [this] { refreshSoon(); };
    connect(&controller, &WorkspaceController::tabAdded, this, soon);
    connect(&controller, &WorkspaceController::tabRemoved, this, soon);
    connect(&controller, &WorkspaceController::tabMoved, this, soon);
    connect(&controller, &WorkspaceController::tabWindowChanged, this, soon);
    connect(&controller, &WorkspaceController::layoutChanged, this, soon);
    connect(&controller, &WorkspaceController::tabAppearanceChanged, this, soon);
    connect(&controller, &WorkspaceController::paneStatusChanged, this, soon);
    connect(&controller, &WorkspaceController::paneMarksChanged, this, soon);
    connect(&controller, &WorkspaceController::windowClosed, this, soon);
    connect(&controller, &WorkspaceController::locksChanged, this, soon);
    m_second.setInterval(1000);
    connect(&m_second, &QTimer::timeout, this, &ActiveSessionsPanel::refresh);
    m_second.start();
    updateButtons();
}

void ActiveSessionsPanel::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    refresh();
}

void ActiveSessionsPanel::refreshSoon() {
    if (isVisible() && !m_soon.isActive()) m_soon.start();
}

void ActiveSessionsPanel::refresh() {
    if (!isVisible() || m_controller.isShuttingDown()) return;
    const Workspace& ws = m_controller.workspace();
    std::vector<ActiveSessionRow> rows;
    rows.reserve(ws.paneCount());
    std::map<std::string, int> notUploaded;  // one look per saved session, not per pane
    for (const Window& w : ws.windows()) {
        const int number = m_controller.windowNumber(w.id);
        for (const TabId tab : ws.windowTabs(w.id)) {
            const auto panes = ws.paneOrder(tab);
            for (const PaneId id : panes) {
                const Pane* pane = ws.pane(id);
                if (pane == nullptr || pane->kind == PaneKind::Scratchpad) continue;  // not a session
                ActiveSessionRow r;
                r.pane = id;
                r.status = pane->status;
                r.window = number;
                r.locked = m_controller.marks(id).locked;
                r.seconds = m_controller.connectedSeconds(id);
                r.name = m_controller.paneName(id);
                r.target = m_controller.paneTarget(id);
                if (!pane->savedSessionId.empty() && m_notUploaded) {
                    const auto [it, fresh] = notUploaded.try_emplace(pane->savedSessionId, 0);
                    if (fresh) it->second = m_notUploaded(pane->savedSessionId);
                    r.notUploaded = it->second;
                }
                rows.push_back(std::move(r));
            }
        }
    }
    m_model->setRows(std::move(rows));
    updateButtons();
}

std::vector<PaneId> ActiveSessionsPanel::selected() const {
    std::vector<PaneId> out;
    for (const QModelIndex& i : m_view->selectionModel()->selectedRows()) {
        out.push_back(m_model->rows()[static_cast<std::size_t>(m_proxy->mapToSource(i).row())].pane);
    }
    return out;
}

void ActiveSessionsPanel::selectPanes(const std::vector<PaneId>& panes) {
    QItemSelection selection;
    for (int r = 0; r < m_proxy->rowCount(); ++r) {
        const PaneId pane = m_model->rows()[static_cast<std::size_t>(m_proxy->mapToSource(m_proxy->index(r, 0)).row())].pane;
        if (std::find(panes.begin(), panes.end(), pane) != panes.end()) selection.select(m_proxy->index(r, 0), m_proxy->index(r, ActiveSessionsModel::kColumns - 1));
    }
    m_view->selectionModel()->select(selection, QItemSelectionModel::ClearAndSelect);
}

void ActiveSessionsPanel::updateButtons() {
    bool canDisconnect = false, canReconnect = false, canClose = false;
    const auto panes = selected();
    for (const PaneId p : panes) {
        canDisconnect = canDisconnect || m_controller.canDisconnect(p);
        canReconnect = canReconnect || m_controller.canReconnect(p);
        canClose = canClose || !m_controller.marks(p).locked;
    }
    m_show->setEnabled(panes.size() == 1);
    m_disconnect->setEnabled(canDisconnect);
    m_reconnect->setEnabled(canReconnect);
    m_close->setEnabled(canClose);
    m_lock->setEnabled(canClose);  // at least one that is not locked
}

void ActiveSessionsPanel::showFirstSelected() {
    if (const auto panes = selected(); !panes.empty()) emit showPane(panes.front());
}

void ActiveSessionsPanel::disconnectSelected() {
    for (const PaneId p : selected()) m_controller.disconnectPane(p);
}

void ActiveSessionsPanel::reconnectSelected() {
    for (const PaneId p : selected()) {
        if (m_controller.canReconnect(p)) m_controller.reconnect(p);
    }
}

void ActiveSessionsPanel::closeSelected() {
    for (const PaneId p : selected()) m_controller.closePane(p);
}

void ActiveSessionsPanel::lockSelected() {
    std::vector<PaneId> open;
    for (const PaneId p : selected()) {
        if (!m_controller.isLocked(p)) open.push_back(p);
    }
    if (!open.empty()) emit lockRequested(open);
}

void ActiveSessionsPanel::fillMenu(QMenu* menu) {
    const auto add = [&](const QString& text, const QPushButton* like, void (ActiveSessionsPanel::*slot)()) {
        menu->addAction(text, this, slot)->setEnabled(like->isEnabled());
    };
    add(tr("&Show"), m_show, &ActiveSessionsPanel::showFirstSelected);
    menu->addSeparator();
    add(tr("&Disconnect"), m_disconnect, &ActiveSessionsPanel::disconnectSelected);
    add(tr("&Reconnect"), m_reconnect, &ActiveSessionsPanel::reconnectSelected);
    add(tr("&Close"), m_close, &ActiveSessionsPanel::closeSelected);
    add(tr("&Lock..."), m_lock, &ActiveSessionsPanel::lockSelected);
}

}  // namespace st::ui
