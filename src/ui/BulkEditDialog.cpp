#include "ui/BulkEditDialog.h"
#include "ui/SendPacingEditor.h"
#include "ui/AntiIdleEditor.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QGridLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QSplitter>
#include <QTableWidget>
#include <QVBoxLayout>
#include <algorithm>
#include <set>

#include "sessions/SessionManager.h"
#include "sessions/Validation.h"
#include "ui/TabMarks.h"
#include "ui/ThemeColors.h"

namespace st::ui {

using namespace st::sessions;

namespace {
QString q(const std::string& s) { return QString::fromUtf8(s.data(), static_cast<qsizetype>(s.size())); }
std::string u8(const QString& s) { return s.toUtf8().toStdString(); }
std::optional<Id> idOf(const QComboBox* box) {
    const QString id = box->currentData().toString();
    return id.isEmpty() ? std::nullopt : std::optional<Id>(u8(id));
}
QWidget* rowOf(QWidget* parent, std::initializer_list<QWidget*> widgets) {
    auto* box = new QWidget(parent);
    auto* layout = new QHBoxLayout(box);
    layout->setContentsMargins(0, 0, 0, 0);
    for (QWidget* w : widgets) {
        w->setParent(box);
        layout->addWidget(w);
    }
    return box;
}
}  // namespace

BulkEditDialog::BulkEditDialog(SessionManager& manager, std::vector<SavedSession> sessions, QWidget* parent)
    : QDialog(parent), m_manager(manager), m_sessions(std::move(sessions)) {
    setWindowTitle(tr("Edit Several Sessions"));
    if (auto profiles = manager.listProfiles(); profiles.ok()) m_names.profiles = std::move(profiles.value());
    if (auto sets = manager.listCredentialSets(); sets.ok()) m_names.credentialSets = std::move(sets.value());

    auto* note = new QLabel(tr("%n session(s) selected. Check the settings to change; everything else stays as it is.", nullptr,
                               static_cast<int>(m_sessions.size())),
                            this);
    note->setWordWrap(true);

    auto* page = new QWidget(this);
    auto* grid = new QGridLayout(page);
    const auto combo = [&](std::initializer_list<std::pair<QString, QVariant>> items) {
        auto* box = new QComboBox(page);
        for (const auto& [text, data] : items) box->addItem(text, data);
        return box;
    };
    const auto spin = [&](int low, int high, int value, const QString& suffix = {}) {
        auto* box = new QSpinBox(page);
        box->setRange(low, high);
        box->setValue(value);
        box->setSuffix(suffix);
        return box;
    };
    m_profile = combo({{tr("(default profile)"), QString()}});
    for (const auto& p : m_names.profiles) m_profile->addItem(q(p.name), q(p.id));
    m_color = new QComboBox(page);
    for (const TabColor c : kTabColors) m_color->addItem(tabColorIcon(c), tabColorName(c), static_cast<int>(c));
    m_enabled = combo({{tr("Yes"), true}, {tr("No"), false}});
    m_favorite = combo({{tr("Yes"), true}, {tr("No"), false}});
    m_port = spin(1, 65535, 22);
    m_user = new QLineEdit(page);
    m_set = combo({{tr("(none)"), QString()}});
    for (const auto& c : m_names.credentialSets) m_set->addItem(q(c.name), q(c.id));
    m_auth = combo({{tr("Automatic (agent, keyboard-interactive, password)"), static_cast<int>(SshAuthMethod::Automatic)},
                    {tr("Password"), static_cast<int>(SshAuthMethod::Password)},
                    {tr("Public key file"), static_cast<int>(SshAuthMethod::PublicKey)},
                    {tr("Keyboard-interactive"), static_cast<int>(SshAuthMethod::KeyboardInteractive)},
                    {tr("SSH agent"), static_cast<int>(SshAuthMethod::Agent)}});
    m_keyFile = new QLineEdit(page);
    m_keyFile->setPlaceholderText(tr("private key file"));
    m_hostKeys = combo({{tr("Ask for unknown hosts (recommended)"), static_cast<int>(KnownHostPolicy::Ask)},
                        {tr("Trust new hosts automatically (changed keys are still rejected)"), static_cast<int>(KnownHostPolicy::AcceptNew)},
                        {tr("Only connect to known hosts"), static_cast<int>(KnownHostPolicy::Strict)}});
    m_termType = new QLineEdit(QStringLiteral("xterm-256color"), page);
    m_timeout = spin(1, 600, 15, tr(" s"));
    m_keepalive = new QCheckBox(tr("On"), page);
    m_keepalive->setChecked(true);
    m_keepaliveInterval = spin(1, 86400, 30, tr(" s"));
    m_keepaliveCount = spin(1, 100, 3, tr(" unanswered"));
    m_reconnect = combo({{tr("Off"), static_cast<int>(st::ssh::ReconnectMode::Off)},
                         {tr("Ask"), static_cast<int>(st::ssh::ReconnectMode::Ask)},
                         {tr("Automatic"), static_cast<int>(st::ssh::ReconnectMode::Automatic)}});
    m_reconnectAttempts = spin(st::ssh::ReconnectSettings::kMinAttempts, st::ssh::ReconnectSettings::kMaxAttempts, st::ssh::ReconnectSettings{}.maxAttempts,
                               tr(" attempts"));
    m_agent = combo({{tr("Off"), false}, {tr("On (only for servers you trust)"), true}});
    m_startup = new QLineEdit(page);
    m_startup->setPlaceholderText(tr("empty = the login shell"));
    m_sftpStart = new QLineEdit(page);
    m_sftpStart->setPlaceholderText(tr("empty = the login (home) directory"));
    m_baud = new QComboBox(page);
    m_baud->setEditable(true);
    for (const int b : {1200, 2400, 4800, 9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600}) m_baud->addItem(QString::number(b));
    m_baud->setCurrentText(QStringLiteral("9600"));
    m_baud->lineEdit()->setAccessibleName(tr("Baud rate"));
    // Names for the second and third editor of a row; the first one takes the setting's name (addRow).
    m_keyFile->setAccessibleName(tr("Private key file"));
    m_keepaliveInterval->setAccessibleName(tr("Keepalive interval"));
    m_keepaliveCount->setAccessibleName(tr("Keepalive failures allowed"));
    m_reconnectAttempts->setAccessibleName(tr("Reconnect attempts"));

    addRow(grid, BulkField::Profile, m_profile);
    addRow(grid, BulkField::TabColor, m_color);
    addRow(grid, BulkField::Enabled, m_enabled);
    addRow(grid, BulkField::Favorite, m_favorite);
    addRow(grid, BulkField::Port, m_port);
    addRow(grid, BulkField::Username, m_user);
    addRow(grid, BulkField::CredentialSet, m_set);
    addRow(grid, BulkField::AuthMethod, rowOf(page, {m_auth, m_keyFile}), m_auth);
    addRow(grid, BulkField::HostKeyPolicy, m_hostKeys);
    addRow(grid, BulkField::TerminalType, m_termType);
    addRow(grid, BulkField::ConnectTimeout, m_timeout);
    addRow(grid, BulkField::Keepalive, rowOf(page, {m_keepalive, m_keepaliveInterval, m_keepaliveCount}), m_keepalive);
    addRow(grid, BulkField::Reconnect, rowOf(page, {m_reconnect, m_reconnectAttempts}), m_reconnect);
    addRow(grid, BulkField::AgentForwarding, m_agent);
    addRow(grid, BulkField::StartupCommand, m_startup);
    addRow(grid, BulkField::SftpStartPath, m_sftpStart);
    addRow(grid, BulkField::BaudRate, m_baud);
    m_sending = new SendPacingEditor(page);
    addRow(grid, BulkField::Sending, m_sending, m_sending->characterDelay());
    m_antiIdle = new AntiIdleEditor(page);
    addRow(grid, BulkField::AntiIdle, m_antiIdle, m_antiIdle->enabledBox());
    grid->setColumnStretch(1, 1);
    for (auto* w : page->findChildren<QComboBox*>()) connect(w, &QComboBox::currentTextChanged, this, &BulkEditDialog::refresh);
    for (auto* w : page->findChildren<QSpinBox*>()) connect(w, &QSpinBox::valueChanged, this, &BulkEditDialog::refresh);
    for (auto* w : {m_user, m_keyFile, m_termType, m_startup, m_sftpStart}) connect(w, &QLineEdit::textChanged, this, &BulkEditDialog::refresh);
    connect(m_keepalive, &QCheckBox::toggled, this, &BulkEditDialog::refresh);
    connect(m_sending, &SendPacingEditor::changed, this, &BulkEditDialog::refresh);
    connect(m_antiIdle, &AntiIdleEditor::changed, this, &BulkEditDialog::refresh);

    auto* area = new QScrollArea(this);
    area->setWidget(page);
    area->setWidgetResizable(true);
    area->setFrameShape(QFrame::NoFrame);
    area->setFocusPolicy(Qt::NoFocus);

    auto* below = new QWidget(this);
    auto* belowLayout = new QVBoxLayout(below);
    belowLayout->setContentsMargins(0, 0, 0, 0);
    m_summary = new QLabel(below);
    m_summary->setWordWrap(true);
    m_preview = new QTableWidget(0, 4, below);
    m_preview->setObjectName(QStringLiteral("bulkPreview"));
    m_preview->setAccessibleName(tr("What will change"));
    m_preview->setHorizontalHeaderLabels({tr("Session"), tr("Setting"), tr("Before"), tr("After")});
    m_preview->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    m_preview->verticalHeader()->hide();
    m_preview->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_preview->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_preview->setTabKeyNavigation(false);
    belowLayout->addWidget(m_summary);
    belowLayout->addWidget(m_preview, 1);

    auto* splitter = new QSplitter(Qt::Vertical, this);
    splitter->addWidget(area);
    splitter->addWidget(below);
    splitter->setChildrenCollapsible(false);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);

    m_problem = new QLabel(this);
    m_problem->setWordWrap(true);
    setTextTone(m_problem, TextTone::Error);
    m_problem->hide();
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    m_apply = buttons->addButton(tr("Apply"), QDialogButtonBox::AcceptRole);
    connect(buttons, &QDialogButtonBox::accepted, this, &BulkEditDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(note);
    layout->addWidget(splitter, 1);
    layout->addWidget(m_problem);
    layout->addWidget(buttons);
    // Linked once everything has its place in the dialog: the rows, then the preview and the buttons.
    m_stops << m_preview << m_apply << buttons->button(QDialogButtonBox::Cancel);
    for (qsizetype i = 1; i < m_stops.size(); ++i) setTabOrder(m_stops[i - 1], m_stops[i]);
    m_stops.front()->setFocus();
    resize(760, 680);
    refresh();
}

void BulkEditDialog::addRow(QGridLayout* grid, BulkField field, QWidget* editor, QWidget* first) {
    if (first == nullptr) first = editor;
    auto* box = new QCheckBox(QString::fromLatin1(bulkFieldName(field)), grid->parentWidget());
    const bool any = std::any_of(m_sessions.begin(), m_sessions.end(), [field](const SavedSession& s) { return bulkFieldApplies(field, s.protocol); });
    box->setEnabled(any);
    if (!any) box->setToolTip(tr("None of the selected sessions has this setting."));
    editor->setEnabled(false);
    first->setAccessibleName(box->text());
    connect(box, &QCheckBox::toggled, this, [this, editor](bool on) {
        editor->setEnabled(on);
        refresh();
    });
    const int row = grid->rowCount();
    grid->addWidget(box, row, 0);
    grid->addWidget(editor, row, 1);
    // Tab goes row by row, in a row from left to right.
    m_stops << box;
    if (editor == first) m_stops << editor;
    else if (auto* sending = qobject_cast<SendPacingEditor*>(editor)) m_stops << sending->characterDelay() << sending->lineDelay() << sending->prompt() << sending->regex() << sending->timeout();
    else if (auto* idle = qobject_cast<AntiIdleEditor*>(editor)) m_stops << idle->enabledBox() << idle->seconds() << idle->text();
    else for (int i = 0; i < editor->layout()->count(); ++i) m_stops << editor->layout()->itemAt(i)->widget();
    m_rows[field] = {box, first};
}

QCheckBox* BulkEditDialog::check(BulkField field) const { return m_rows.at(field).check; }
QWidget* BulkEditDialog::editor(BulkField field) const { return m_rows.at(field).editor; }

BulkChange BulkEditDialog::change() const {
    BulkChange c;
    for (const auto& [field, row] : m_rows) {
        if (row.check->isChecked()) c.fields.insert(field);
    }
    SavedSession& v = c.values;
    v.profileId = idOf(m_profile);
    v.tabColor = static_cast<TabColor>(m_color->currentData().toInt());
    v.enabled = m_enabled->currentData().toBool();
    v.favorite = m_favorite->currentData().toBool();
    v.credentialSetId = idOf(m_set);
    v.ssh.port = m_port->value();
    v.ssh.username = u8(m_user->text().trimmed());
    v.ssh.auth = static_cast<SshAuthMethod>(m_auth->currentData().toInt());
    v.ssh.privateKeyPath = u8(m_keyFile->text().trimmed());
    v.ssh.hostKeyPolicy = static_cast<KnownHostPolicy>(m_hostKeys->currentData().toInt());
    v.ssh.terminalType = u8(m_termType->text().trimmed());
    v.ssh.connectTimeoutSeconds = m_timeout->value();
    v.ssh.keepaliveEnabled = m_keepalive->isChecked();
    v.ssh.keepaliveIntervalSeconds = m_keepaliveInterval->value();
    v.ssh.keepaliveCountMax = m_keepaliveCount->value();
    v.ssh.reconnectMode = static_cast<st::ssh::ReconnectMode>(m_reconnect->currentData().toInt());
    v.ssh.reconnectMaxAttempts = m_reconnectAttempts->value();
    v.ssh.forwardAgent = m_agent->currentData().toBool();
    v.ssh.startupCommand = u8(m_startup->text().trimmed());
    v.ssh.sftpStartPath = u8(m_sftpStart->text().trimmed());
    v.serial.baudRate = m_baud->currentText().trimmed().toInt();
    v.sendPacing = m_sending->pacing();
    v.antiIdle = m_antiIdle->value();
    return c;
}

void BulkEditDialog::refresh() {
    if (m_apply == nullptr) return;  // still being built
    const auto method = static_cast<SshAuthMethod>(m_auth->currentData().toInt());
    m_keyFile->setEnabled(method == SshAuthMethod::PublicKey);
    const BulkChange c = change();
    auto rows = previewBulk(m_sessions, c, m_names);
    std::ranges::stable_partition(rows, [](const BulkPreviewRow& r) { return r.changes; });  // what changes comes first
    std::set<Id> changed;
    int without = 0;
    m_preview->setUpdatesEnabled(false);
    m_preview->setRowCount(static_cast<int>(rows.size()));
    for (int r = 0; r < static_cast<int>(rows.size()); ++r) {
        const auto& row = rows[static_cast<std::size_t>(r)];
        if (row.changes) changed.insert(row.session);
        if (!row.applies) ++without;
        const QString after = !row.applies ? tr("does not have this setting") : row.changes ? q(row.after) : tr("no change");
        const QString texts[] = {q(row.sessionName), QString::fromLatin1(bulkFieldName(row.field)), q(row.before), after};
        for (int col = 0; col < 4; ++col) {
            auto* item = new QTableWidgetItem(texts[col]);
            if (!row.changes) item->setForeground(palette().brush(QPalette::Disabled, QPalette::Text));
            m_preview->setItem(r, col, item);
        }
    }
    m_preview->setUpdatesEnabled(true);
    if (c.fields.empty()) {
        m_summary->setText(tr("Nothing is checked, so nothing would change."));
    } else {
        QString text = tr("%1 of %2 sessions would change.").arg(changed.size()).arg(m_sessions.size());
        if (without > 0) text += QLatin1Char(' ') + tr("%n value(s) do not apply to the session's protocol and are left out.", nullptr, without);
        m_summary->setText(text + QLatin1Char(' ') + tr("You can undo the change as one step."));
    }
    // The first reason why it could not be stored, before the attempt.
    QString why;
    for (const auto& s : m_sessions) {
        if (!changed.contains(s.id)) continue;
        for (const auto& issue : validate(applyBulk(s, c), m_manager.validationContext())) {
            if (issue.severity == Issue::Severity::Error && why.isEmpty()) why = tr("\"%1\": %2").arg(q(s.name), q(issue.message));
        }
        if (!why.isEmpty()) break;
    }
    m_problem->setText(why);
    m_problem->setVisible(!why.isEmpty());
    m_apply->setEnabled(!changed.empty() && why.isEmpty());
}

void BulkEditDialog::accept() {
    const BulkChange c = change();
    std::vector<SavedSession> edited;
    std::set<Id> changed;
    for (const auto& row : previewBulk(m_sessions, c, m_names)) {
        if (row.changes) changed.insert(row.session);
    }
    for (const auto& s : m_sessions) {
        if (changed.contains(s.id)) edited.push_back(applyBulk(s, c));
    }
    if (edited.empty()) return;
    const int n = static_cast<int>(edited.size());
    if (const auto status = m_manager.updateSessions(std::move(edited)); !status.ok()) {
        m_problem->setText(q(status.error().message));
        m_problem->show();
        return;
    }
    m_changed = n;
    QDialog::accept();
}

}  // namespace st::ui
