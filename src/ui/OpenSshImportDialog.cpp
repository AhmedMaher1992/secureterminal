#include "ui/OpenSshImportDialog.h"

#include <QDir>
#include <QComboBox>
#include <QFile>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

#include "sessions/SessionManager.h"

namespace st::ui {

namespace {
QString q(const std::string& s) { return QString::fromUtf8(s.data(), static_cast<qsizetype>(s.size())); }

QString defaultUserName() {
    const QByteArray name = qgetenv("USERNAME");
    return name.isEmpty() ? QStringLiteral("user") : QString::fromLocal8Bit(name);
}
}  // namespace

OpenSshImportDialog::OpenSshImportDialog(st::sessions::SessionManager& manager, const QString& initialPath, QWidget* parent)
    : QDialog(parent), m_manager(manager) {
    setWindowTitle(tr("Import OpenSSH Configuration"));
    resize(900, 600);
    m_path = new QLineEdit(QDir::toNativeSeparators(initialPath));
    auto* browseButton = new QPushButton(tr("Browse..."));
    auto* reload = new QPushButton(tr("Load"));
    auto* pathRow = new QHBoxLayout;
    auto* pathLabel = new QLabel(tr("Configuration &file:"));
    pathLabel->setBuddy(m_path);  // names the field for screen readers (Phase 12)
    pathRow->addWidget(pathLabel);
    pathRow->addWidget(m_path, 1);
    pathRow->addWidget(browseButton);
    pathRow->addWidget(reload);

    m_table = new QTableWidget(0, 5);
    m_table->setAccessibleName(tr("Hosts found"));  // Phase 12: no label names it
    m_table->setHorizontalHeaderLabels({tr("Host"), tr("Target"), tr("Jump hosts"), tr("Forwards"), tr("Notes")});
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setSelectionMode(QAbstractItemView::SingleSelection);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->horizontalHeader()->setStretchLastSection(true);
    m_table->verticalHeader()->hide();
    m_details = new QPlainTextEdit;
    m_details->setAccessibleName(tr("Details of the selected host"));  // Phase 12: no label names it
    m_details->setReadOnly(true);
    m_conflict = new QComboBox;
    m_conflict->setAccessibleName(tr("When a session with the same name exists"));
    m_conflict->addItem(tr("Skip existing sessions"), static_cast<int>(st::sessions::ImportConflict::Skip));
    m_conflict->addItem(tr("Create a copy"), static_cast<int>(st::sessions::ImportConflict::CreateCopy));
    m_conflict->addItem(tr("Replace existing sessions"), static_cast<int>(st::sessions::ImportConflict::Replace));
    m_import = new QPushButton(tr("Import selected"));
    auto* closeButton = new QPushButton(tr("Close"));
    m_summary = new QLabel;
    auto* bottom = new QHBoxLayout;
    bottom->addWidget(new QLabel(tr("If a session with the same name exists:")));
    bottom->addWidget(m_conflict);
    bottom->addStretch();
    bottom->addWidget(m_summary);
    bottom->addWidget(m_import);
    bottom->addWidget(closeButton);
    auto* note = new QLabel(tr("Nothing in the file is executed (ProxyCommand, LocalCommand and Match exec are ignored). "
                               "Passwords are never read; imported forwarding rules are created disabled and no port is opened by importing."));
    note->setWordWrap(true);
    auto* layout = new QVBoxLayout(this);
    layout->addLayout(pathRow);
    layout->addWidget(note);
    layout->addWidget(m_table, 3);
    layout->addWidget(new QLabel(tr("Details, warnings and unsupported settings:")));
    layout->addWidget(m_details, 2);
    layout->addLayout(bottom);

    connect(browseButton, &QPushButton::clicked, this, [this] { browse(); });
    connect(reload, &QPushButton::clicked, this, [this] { loadFile(m_path->text()); });
    connect(m_import, &QPushButton::clicked, this, [this] { (void)importChecked(); });
    connect(closeButton, &QPushButton::clicked, this, &QDialog::accept);
    connect(m_table, &QTableWidget::itemSelectionChanged, this, [this] { showDetails(); });
    m_import->setEnabled(false);
    if (!initialPath.isEmpty() && QFile::exists(initialPath)) loadFile(initialPath);
}

void OpenSshImportDialog::browse() {
    const QString path = QFileDialog::getOpenFileName(this, tr("OpenSSH configuration"), m_path->text());
    if (!path.isEmpty()) {
        m_path->setText(path);
        loadFile(path);
    }
}

bool OpenSshImportDialog::loadFile(const QString& path) {
    st::sshimport::ParseOptions options;
    options.homeDirectory = st::sshimport::defaultHomeDirectory();
    options.includeBase = options.homeDirectory.empty() ? std::string() : options.homeDirectory + "/.ssh";
    const auto parsed = st::sshimport::parseFile(path.toStdString(), options);
    m_result = st::sshimport::buildImport(parsed, options);
    m_table->setRowCount(0);
    bool readable = true;
    for (const auto& d : m_result.diagnostics) {
        if (d.severity == st::sshimport::Diagnostic::Severity::Error && d.line == 0 && d.file == path.toStdString()) readable = false;
    }
    for (std::size_t i = 0; i < m_result.hosts.size(); ++i) {
        const auto& h = m_result.hosts[i];
        const int row = m_table->rowCount();
        m_table->insertRow(row);
        auto* name = new QTableWidgetItem(q(h.alias));
        name->setFlags((name->flags() | Qt::ItemIsUserCheckable) & ~Qt::ItemIsEditable);
        name->setCheckState(h.importable ? Qt::Checked : Qt::Unchecked);
        if (!h.importable) name->setFlags(name->flags() & ~Qt::ItemIsUserCheckable);
        m_table->setItem(row, 0, name);
        const QString target = QStringLiteral("%1%2:%3").arg(h.user.empty() ? QString() : q(h.user) + "@", q(h.hostName)).arg(h.port);
        m_table->setItem(row, 1, new QTableWidgetItem(target));
        m_table->setItem(row, 2, new QTableWidgetItem(q(h.proxyJumpText)));
        m_table->setItem(row, 3, new QTableWidgetItem(QString::number(h.forwards.size())));
        const int notes = static_cast<int>(h.warnings.size() + h.unsupported.size());
        m_table->setItem(row, 4, new QTableWidgetItem(notes == 0 ? QString() : tr("%n note(s)", nullptr, notes)));
    }
    m_table->resizeColumnsToContents();
    m_import->setEnabled(!m_result.hosts.empty());
    m_summary->setText(readable ? tr("%1 host(s) found").arg(m_result.hosts.size()) : tr("The file could not be read"));
    m_details->setPlainText(detailsText());
    return readable;
}

int OpenSshImportDialog::candidateCount() const { return m_table->rowCount(); }

void OpenSshImportDialog::setChecked(int row, bool checked) {
    if (auto* item = m_table->item(row, 0)) item->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
}

void OpenSshImportDialog::setConflictPolicy(st::sessions::ImportConflict policy) {
    m_conflict->setCurrentIndex(m_conflict->findData(static_cast<int>(policy)));
}

QString OpenSshImportDialog::detailsText() const {
    QStringList lines;
    lines << tr("Files read:");
    for (const auto& f : m_result.files) lines << "  " + q(f);
    if (!m_result.skippedPatterns.empty()) {
        QStringList p;
        for (const auto& s : m_result.skippedPatterns) p << q(s);
        lines << tr("Wildcard Host patterns (they only supply defaults and are not imported as sessions): %1").arg(p.join(", "));
    }
    using Sev = st::sshimport::Diagnostic::Severity;
    for (const auto& d : m_result.diagnostics) {
        const QString sev = d.severity == Sev::Error ? tr("error") : d.severity == Sev::Warning ? tr("warning") : tr("info");
        lines << QStringLiteral("%1 %2:%3  %4").arg(sev, q(d.file)).arg(d.line).arg(q(d.message));
    }
    const auto rows = m_table->selectionModel() ? m_table->selectionModel()->selectedRows() : QModelIndexList();
    if (!rows.isEmpty() && rows.front().row() < static_cast<int>(m_result.hosts.size())) {
        const auto& h = m_result.hosts[static_cast<std::size_t>(rows.front().row())];
        lines << QString() << tr("%1 (%2:%3)").arg(q(h.alias), q(h.sourceFile)).arg(h.sourceLine);
        for (const auto& u : h.unsupported) lines << tr("  not imported: %1").arg(q(u));
        for (const auto& w : h.warnings) lines << tr("  warning: %1").arg(q(w));
        for (const auto& f : h.forwards) lines << tr("  forward: %1").arg(q(st::forwarding::describe(f.rule)));
    }
    return lines.join('\n');
}

void OpenSshImportDialog::showDetails() { m_details->setPlainText(detailsText()); }

st::sessions::ImportSummary OpenSshImportDialog::importChecked() {
    std::vector<st::sshimport::ImportCandidate> chosen;
    for (int row = 0; row < m_table->rowCount(); ++row) {
        if (m_table->item(row, 0)->checkState() == Qt::Checked) chosen.push_back(m_result.hosts[static_cast<std::size_t>(row)]);
    }
    st::sessions::ImportOptions options;
    options.conflict = static_cast<st::sessions::ImportConflict>(m_conflict->currentData().toInt());
    options.defaultUser = defaultUserName().toStdString();
    const auto summary = st::sessions::importCandidates(m_manager, chosen, options);
    using R = st::sessions::ImportOutcome::Result;
    const QString text = tr("%1 created, %2 copied, %3 replaced, %4 skipped, %5 failed")
                             .arg(summary.count(R::Created)).arg(summary.count(R::CreatedCopy)).arg(summary.count(R::Replaced))
                             .arg(summary.count(R::SkippedExisting)).arg(summary.count(R::Failed));
    m_summary->setText(text);
    QStringList failed;
    for (const auto& o : summary.outcomes) {
        if (o.result == R::Failed) failed << QStringLiteral("%1: %2").arg(q(o.alias), q(o.message));
    }
    m_details->setPlainText(failed.isEmpty() ? text : text + "\n\n" + failed.join('\n'));
    if (!m_silent) QMessageBox::information(this, windowTitle(), text);
    return summary;
}

}  // namespace st::ui
