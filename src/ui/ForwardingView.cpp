#include "ui/ForwardingView.h"
#include "ui/ThemeColors.h"
#include "ui/ReconnectScheduler.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLineEdit>
#include <QMessageBox>
#include <QSpinBox>
#include <QUuid>
#include <QVBoxLayout>

namespace st::ui {

using st::forwarding::ForwardKind;
using st::forwarding::ForwardRule;
using st::forwarding::ForwardState;
using st::forwarding::ForwardStatus;

namespace {
QString q(const std::string& s) { return QString::fromUtf8(s.data(), static_cast<qsizetype>(s.size())); }

QString kindText(ForwardKind k) {
    switch (k) {
        case ForwardKind::Local: return QObject::tr("Local (-L)");
        case ForwardKind::Remote: return QObject::tr("Remote (-R)");
        case ForwardKind::Dynamic: return QObject::tr("Dynamic SOCKS5 (-D)");
    }
    return {};
}

QString endpoint(const std::string& host, int port) {
    const QString h = host.find(':') != std::string::npos ? QStringLiteral("[%1]").arg(q(host)) : q(host);
    return QStringLiteral("%1:%2").arg(h).arg(port);
}
}  // namespace

// ------------------------------------------------------------------------------------------------ model

void ForwardingRulesModel::setRules(std::vector<ForwardRule> rules) {
    beginResetModel();
    m_rules = std::move(rules);
    endResetModel();
}

void ForwardingRulesModel::setStatus(const QString& id, const ForwardStatus& status) {
    m_status[id] = status;
    for (std::size_t i = 0; i < m_rules.size(); ++i) {
        if (q(m_rules[i].id) == id) {
            emit dataChanged(index(static_cast<int>(i), 0), index(static_cast<int>(i), ColumnCount - 1));
            return;
        }
    }
}

void ForwardingRulesModel::clearStatuses() {
    m_status.clear();
    if (!m_rules.empty()) emit dataChanged(index(0, 0), index(static_cast<int>(m_rules.size()) - 1, ColumnCount - 1));
}

const ForwardRule* ForwardingRulesModel::ruleAt(int row) const {
    return row >= 0 && row < static_cast<int>(m_rules.size()) ? &m_rules[static_cast<std::size_t>(row)] : nullptr;
}

std::optional<ForwardStatus> ForwardingRulesModel::statusOf(const QString& id) const {
    const auto it = m_status.find(id);
    return it == m_status.end() ? std::nullopt : std::optional<ForwardStatus>(*it);
}

QVariant ForwardingRulesModel::headerData(int section, Qt::Orientation orientation, int role) const {
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole) return {};
    switch (section) {
        case Name: return tr("Name");
        case Type: return tr("Type");
        case Listen: return tr("Listens on");
        case Destination: return tr("Destination");
        case State: return tr("State");
        case Connections: return tr("Connections");
        case Detail: return tr("Detail");
    }
    return {};
}

QVariant ForwardingRulesModel::data(const QModelIndex& index, int role) const {
    const ForwardRule* r = ruleAt(index.row());
    if (r == nullptr) return {};
    const auto st = statusOf(q(r->id));
    if (role == Qt::ToolTipRole && index.column() == Detail && st) {
        return q(st->error.detail.empty() ? st->error.message : st->error.message + " (" + st->error.detail + ")");
    }
    if (role != Qt::DisplayRole) return {};
    switch (index.column()) {
        case Name: return q(r->name.empty() ? st::forwarding::describe(*r) : r->name);
        case Type: return kindText(r->kind);
        case Listen: {
            const bool remote = r->kind == ForwardKind::Remote;
            const std::string host = r->bindAddress.empty() ? "localhost" : r->bindAddress;
            const bool active = st && st->state == ForwardState::Active;
            const int port = active && st->boundPort != 0 ? st->boundPort : r->bindPort;  // the actual port
            const QString text = endpoint(host, port) + (active && r->bindPort == 0 ? tr(" (assigned)") : QString());
            return remote ? tr("server %1").arg(text) : text;
        }
        case Destination: return r->kind == ForwardKind::Dynamic ? tr("chosen by the client") : endpoint(r->destHost, r->destPort);
        case State: return QString::fromLatin1(st::forwarding::toString(st ? st->state : ForwardState::Disabled));
        case Connections: return st ? tr("%1 active / %2 total").arg(st->activeConnections).arg(st->totalConnections) : QString();
        case Detail:
            if (!st) return {};
            if (st->state == ForwardState::Failed) return q(st->error.message);
            if (!st->lastConnectionError.empty()) return tr("last connection failed: %1").arg(q(st->lastConnectionError));
            if (st->rejectedConnections > 0) return tr("%1 refused (limit)").arg(st->rejectedConnections);
            return {};
    }
    return {};
}

// ------------------------------------------------------------------------------------------------ rule dialog

ForwardRuleDialog::ForwardRuleDialog(const ForwardRule& rule, QWidget* parent) : QDialog(parent), m_rule(rule) {
    setWindowTitle(tr("Forwarding rule"));
    auto* form = new QFormLayout;
    m_name = new QLineEdit(q(rule.name));
    m_kind = new QComboBox;
    for (auto k : {ForwardKind::Local, ForwardKind::Remote, ForwardKind::Dynamic}) m_kind->addItem(kindText(k), static_cast<int>(k));
    m_kind->setCurrentIndex(m_kind->findData(static_cast<int>(rule.kind)));
    m_bindAddress = new QLineEdit(q(rule.bindAddress));
    m_bindPort = new QSpinBox;
    m_bindPort->setRange(0, 65535);
    m_bindPort->setValue(rule.bindPort);
    m_bindPort->setSpecialValueText(tr("0 (assigned automatically)"));
    m_destHost = new QLineEdit(q(rule.destHost));
    m_destPort = new QSpinBox;
    m_destPort->setRange(0, 65535);
    m_destPort->setValue(rule.destPort);
    m_external = new QCheckBox(tr("Allow this port to be reached from other computers"));
    m_external->setChecked(rule.allowExternalBind);
    m_enabled = new QCheckBox(tr("Start with the session when \"start forwarding on connect\" is on"));
    m_enabled->setChecked(rule.enabled);
    m_warning = new QLabel;
    m_warning->setWordWrap(true);
    setTextTone(m_warning, TextTone::Notice);
    m_error = new QLabel;
    m_error->setWordWrap(true);
    setTextTone(m_error, TextTone::Error);
    m_destLabel = new QLabel(tr("Destination host"));
    form->addRow(tr("Name"), m_name);
    form->addRow(tr("Type"), m_kind);
    form->addRow(tr("Bind address"), m_bindAddress);
    form->addRow(tr("Bind port"), m_bindPort);
    form->addRow(m_destLabel, m_destHost);
    form->addRow(tr("Destination port"), m_destPort);
    form->addRow(QString(), m_external);
    form->addRow(QString(), m_enabled);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    auto* layout = new QVBoxLayout(this);
    layout->addLayout(form);
    layout->addWidget(m_warning);
    layout->addWidget(m_error);
    layout->addWidget(buttons);
    connect(m_kind, &QComboBox::currentIndexChanged, this, [this] { updateVisibility(); });
    connect(m_bindAddress, &QLineEdit::textChanged, this, [this] { updateVisibility(); });
    connect(m_external, &QCheckBox::toggled, this, [this] { updateVisibility(); });
    updateVisibility();
}

ForwardRule ForwardRuleDialog::rule() const {
    ForwardRule r = m_rule;
    r.name = m_name->text().trimmed().toStdString();
    r.kind = static_cast<ForwardKind>(m_kind->currentData().toInt());
    r.bindAddress = m_bindAddress->text().trimmed().toStdString();
    r.bindPort = static_cast<std::uint16_t>(m_bindPort->value());
    r.destHost = r.kind == ForwardKind::Dynamic ? std::string() : m_destHost->text().trimmed().toStdString();
    r.destPort = r.kind == ForwardKind::Dynamic ? 0 : static_cast<std::uint16_t>(m_destPort->value());
    r.allowExternalBind = m_external->isChecked();
    r.enabled = m_enabled->isChecked();
    if (r.id.empty()) r.id = QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
    return r;
}

void ForwardRuleDialog::updateVisibility() {
    const auto kind = static_cast<ForwardKind>(m_kind->currentData().toInt());
    const bool dynamic = kind == ForwardKind::Dynamic;
    m_destHost->setEnabled(!dynamic);
    m_destPort->setEnabled(!dynamic);
    m_destLabel->setText(kind == ForwardKind::Remote ? tr("Local destination host") : tr("Destination host"));
    const std::string bind = m_bindAddress->text().trimmed().toStdString();
    const bool exposed = bind == "*" || (!bind.empty() && !st::forwarding::isLoopbackAddress(bind));
    m_warning->setText(exposed ? tr("This address is not loopback: anyone who can reach this computer (or the server, for remote forwards) "
                                    "can use the forwarded port. Tick the box above only if that is intended.")
                               : QString());
}

void ForwardRuleDialog::accept() {
    if (const auto problem = st::forwarding::validate(rule())) {
        m_error->setText(q(*problem));
        return;
    }
    QDialog::accept();
}

// ------------------------------------------------------------------------------------------------ view

ForwardingView::ForwardingView(QWidget* parent) : QWidget(parent) {
    m_model = new ForwardingRulesModel(this);
    m_table = new QTableView(this);
    m_table->setAccessibleName(tr("Forwarding rules"));  // Phase 12: no label names it
    m_table->setModel(m_model);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->verticalHeader()->hide();
    m_table->horizontalHeader()->setStretchLastSection(true);
    m_table->setColumnWidth(ForwardingRulesModel::Name, 160);
    m_table->setColumnWidth(ForwardingRulesModel::Listen, 190);
    m_table->setColumnWidth(ForwardingRulesModel::Destination, 190);
    // Wide enough for "Dynamic SOCKS (-D)" (Phase 12 gallery: it was cut to "Dynamic SOCK...").
    m_table->horizontalHeader()->setSectionResizeMode(ForwardingRulesModel::Type, QHeaderView::ResizeToContents);
    m_connection = new QLabel(tr("Not connected"));
    const auto button = [this](const QString& text) { return new QPushButton(text, this); };
    m_connect = button(tr("Connect"));
    m_disconnect = button(tr("Disconnect"));
    m_add = button(tr("Add..."));
    m_edit = button(tr("Edit..."));
    m_delete = button(tr("Delete"));
    m_start = button(tr("Start"));
    m_stop = button(tr("Stop"));
    m_startAll = button(tr("Start all"));
    m_stopAll = button(tr("Stop all"));
    m_copy = button(tr("Copy port"));
    auto* bar = new QHBoxLayout;
    for (auto* b : {m_connect, m_disconnect, m_add, m_edit, m_delete, m_start, m_stop, m_startAll, m_stopAll, m_copy}) bar->addWidget(b);
    bar->addStretch();
    bar->addWidget(m_connection);
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);
    m_reconnectBar = new ReconnectBar(this);
    layout->addWidget(m_reconnectBar);
    layout->addLayout(bar);
    layout->addWidget(m_table);

    connect(m_connect, &QPushButton::clicked, this, &ForwardingView::connectRequested);
    connect(m_disconnect, &QPushButton::clicked, this, &ForwardingView::disconnectRequested);
    connect(m_add, &QPushButton::clicked, this, [this] { addRuleInteractively(); });
    connect(m_edit, &QPushButton::clicked, this, [this] { editSelectedInteractively(); });
    connect(m_table, &QTableView::doubleClicked, this, [this] { editSelectedInteractively(); });
    connect(m_delete, &QPushButton::clicked, this, [this] {
        const QStringList ids = selectedIds();
        if (ids.isEmpty()) return;
        if (QMessageBox::question(this, tr("Delete forwarding rule"), tr("Delete %n selected rule(s)?", nullptr, ids.size())) != QMessageBox::Yes) return;
        for (const QString& id : ids) emit ruleDeleted(id);
    });
    connect(m_start, &QPushButton::clicked, this, [this] { emit startRequested(selectedIds()); });
    connect(m_stop, &QPushButton::clicked, this, [this] { emit stopRequested(selectedIds()); });
    connect(m_startAll, &QPushButton::clicked, this, &ForwardingView::startAllRequested);
    connect(m_stopAll, &QPushButton::clicked, this, &ForwardingView::stopAllRequested);
    connect(m_copy, &QPushButton::clicked, this, [this] { copySelectedPort(); });
    connect(m_table->selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] { updateButtons(); });
    connect(m_model, &QAbstractItemModel::dataChanged, this, [this] { updateButtons(); });
    connect(m_model, &QAbstractItemModel::modelReset, this, [this] { updateButtons(); });
    updateButtons();
}

QStringList ForwardingView::selectedIds() const {
    QStringList ids;
    for (const QModelIndex& i : m_table->selectionModel()->selectedRows()) {
        if (const auto* r = m_model->ruleAt(i.row())) ids << q(r->id);
    }
    return ids;
}

void ForwardingView::setReconnectScheduler(ReconnectScheduler* scheduler) { m_reconnectBar->setScheduler(scheduler); }

void ForwardingView::setConnectionText(const QString& text, bool connected) {
    m_connection->setText(text);
    m_connected = connected;
    updateButtons();
}

void ForwardingView::updateButtons() {
    const bool any = !m_table->selectionModel()->selectedRows().isEmpty();
    m_connect->setEnabled(!m_connected);
    m_disconnect->setEnabled(m_connected);
    m_edit->setEnabled(any);
    m_delete->setEnabled(any);
    m_start->setEnabled(any && m_connected);
    m_stop->setEnabled(any && m_connected);
    m_startAll->setEnabled(m_connected && m_model->rowCount() > 0);
    m_stopAll->setEnabled(m_connected && m_model->rowCount() > 0);
    bool portKnown = false;
    for (const QString& id : selectedIds()) {
        const auto st = m_model->statusOf(id);
        portKnown = portKnown || (st && st->boundPort != 0);
    }
    m_copy->setEnabled(portKnown);
}

void ForwardingView::addRuleInteractively() {
    ForwardRule blank;
    blank.name = tr("New rule").toStdString();
    ForwardRuleDialog dialog(blank, this);
    if (dialog.exec() == QDialog::Accepted) emit ruleAdded(dialog.rule());
}

void ForwardingView::editSelectedInteractively() {
    const QStringList ids = selectedIds();
    if (ids.size() != 1) return;
    for (const ForwardRule& r : m_model->rules()) {
        if (q(r.id) == ids.front()) {
            ForwardRuleDialog dialog(r, this);
            if (dialog.exec() == QDialog::Accepted) emit ruleEdited(dialog.rule());
            return;
        }
    }
}

void ForwardingView::copySelectedPort() {
    for (const QString& id : selectedIds()) {
        const auto st = m_model->statusOf(id);
        if (st && st->boundPort != 0) {
            QApplication::clipboard()->setText(QString::number(st->boundPort));  // the actual (possibly assigned) port
            return;
        }
    }
}

}  // namespace st::ui
