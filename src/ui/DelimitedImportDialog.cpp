#include "ui/DelimitedImportDialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QStringDecoder>
#include <QTableWidget>
#include <QVBoxLayout>
#include <algorithm>

#include "security/SecureString.h"
#include "sessions/OtherImports.h"
#include "ui/ThemeColors.h"

namespace st::ui {

using st::textimport::Field;

namespace {
QString q(const std::string& s) { return QString::fromUtf8(s.data(), static_cast<qsizetype>(s.size())); }
enum MappingColumn { Heading, Example, Use };
constexpr int kExampleChars = 60;
}  // namespace

std::string textFileToUtf8(const QByteArray& bytes, QString* note) {
    if (note != nullptr) note->clear();
    const bool utf16 = bytes.startsWith("\xff\xfe") || bytes.startsWith("\xfe\xff");
    if (!utf16) {
        QStringDecoder utf8(QStringDecoder::Utf8);
        const QString text = utf8.decode(bytes);
        if (!utf8.hasError()) return text.toStdString();
    }
    if (utf16) {
        QStringDecoder decoder(QStringDecoder::Utf16);  // the mark says which byte order
        const QString text = decoder.decode(bytes);
        return text.toStdString();
    }
    if (note != nullptr) *note = DelimitedImportDialog::tr("The file is not UTF-8; it was read in the Windows code page. Check names with special characters.");
    QStringDecoder local(QStringDecoder::System);
    const QString text = local.decode(bytes);
    return text.toStdString();
}

DelimitedImportDialog::DelimitedImportDialog(const QString& fileName, const QByteArray& bytes, st::sessions::SavedSession defaults, QWidget* parent)
    : QDialog(parent), m_defaults(std::move(defaults)) {
    setWindowTitle(tr("Import Delimited Text"));
    resize(680, 520);
    m_text = textFileToUtf8(bytes, &m_note);

    auto* intro = new QLabel(tr("%1: say what each column is. Nothing is stored before the preview that follows.").arg(fileName), this);
    intro->setWordWrap(true);
    m_delimiter = new QComboBox(this);
    m_delimiter->addItem(tr("Comma"), QChar(u','));
    m_delimiter->addItem(tr("Semicolon"), QChar(u';'));
    m_delimiter->addItem(tr("Tab"), QChar(u'\t'));
    m_delimiter->addItem(tr("Vertical bar"), QChar(u'|'));
    m_delimiter->setCurrentIndex(std::max(0, m_delimiter->findData(QChar(QLatin1Char(st::textimport::guessDelimiter(m_text))))));
    m_header = new QCheckBox(tr("The first row holds the headings"), this);
    m_user = new QLineEdit(q(m_defaults.ssh.username), this);
    m_user->setPlaceholderText(tr("for SSH sessions without a user name in the file"));
    auto* form = new QFormLayout;
    form->addRow(tr("Columns are separated by"), m_delimiter);
    form->addRow(QString(), m_header);
    form->addRow(tr("User name"), m_user);

    m_columns = new QTableWidget(0, 3, this);
    m_columns->setObjectName(QStringLiteral("csvColumns"));
    m_columns->setAccessibleName(tr("Columns of the file"));
    m_columns->setHorizontalHeaderLabels({tr("Column"), tr("First value"), tr("Use as")});
    m_columns->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    m_columns->verticalHeader()->hide();
    m_columns->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_columns->setSelectionMode(QAbstractItemView::NoSelection);
    m_columns->setTabKeyNavigation(false);
    m_summary = new QLabel(this);
    m_summary->setWordWrap(true);
    m_problem = new QLabel(this);
    m_problem->setWordWrap(true);
    setTextTone(m_problem, TextTone::Error);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    m_next = buttons->addButton(tr("Preview..."), QDialogButtonBox::AcceptRole);
    m_cancel = buttons->button(QDialogButtonBox::Cancel);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto* layout = new QVBoxLayout(this);
    layout->addWidget(intro);
    layout->addLayout(form);
    layout->addWidget(m_columns, 1);
    layout->addWidget(m_summary);
    layout->addWidget(m_problem);
    layout->addWidget(buttons);

    connect(m_delimiter, &QComboBox::currentIndexChanged, this, [this] { parse(true); });
    connect(m_header, &QCheckBox::toggled, this, [this] { parse(false); });
    connect(m_user, &QLineEdit::textChanged, this, &DelimitedImportDialog::refresh);
    parse(true);
}

DelimitedImportDialog::~DelimitedImportDialog() {
    st::security::secureZero(m_text.data(), m_text.size());  // the file may have held passwords
}

void DelimitedImportDialog::parse(bool guessHeader) {
    const char delimiter = static_cast<char>(m_delimiter->currentData().toChar().toLatin1());
    auto parsed = st::textimport::parse(m_text, delimiter, guessHeader ? std::nullopt : std::optional<bool>(m_header->isChecked()));
    m_table = std::move(parsed.table);
    m_columns->setRowCount(0);
    if (!m_table) {
        m_problem->setText(tr("The file cannot be read as a table: %1").arg(q(parsed.error)));
        refresh();
        return;
    }
    m_problem->clear();
    {
        const QSignalBlocker quiet(m_header);
        m_header->setChecked(m_table->hasHeader);
    }
    std::vector<bool> taken(static_cast<std::size_t>(Field::Description) + 1, false);
    const int n = static_cast<int>(m_table->header.size());
    m_columns->setRowCount(n);
    for (int c = 0; c < n; ++c) {
        const auto column = static_cast<std::size_t>(c);
        const bool secret = m_table->secret[column];
        m_columns->setItem(c, Heading, new QTableWidgetItem(q(m_table->header[column])));
        QString example;
        for (const auto& row : m_table->rows) {
            if (row[column].empty()) continue;
            // An address can carry a password; such a row is refused later and is not shown here, either.
            example = st::textimport::addressHasPassword(row[column]) ? tr("(contains a password; not shown)") : q(row[column]).left(kExampleChars);
            break;
        }
        m_columns->setItem(c, Example, new QTableWidgetItem(secret ? QString() : example));
        if (secret) {
            m_columns->setItem(c, Use, new QTableWidgetItem(tr("Not imported (password or key)")));
            continue;
        }
        auto* use = new QComboBox(m_columns);
        use->setAccessibleName(tr("Use column \"%1\" as").arg(q(m_table->header[column])));
        for (const auto& [text, field] : std::initializer_list<std::pair<QString, Field>>{{tr("(do not import)"), Field::Ignore},
                                                                                          {tr("Name"), Field::Name},
                                                                                          {tr("Folder (A/B for nested ones)"), Field::Folder},
                                                                                          {tr("Protocol"), Field::Protocol},
                                                                                          {tr("Host"), Field::Host},
                                                                                          {tr("Port"), Field::Port},
                                                                                          {tr("User name"), Field::Username},
                                                                                          {tr("Notes"), Field::Description}}) {
            use->addItem(text, static_cast<int>(field));
        }
        if (m_table->hasHeader) {
            const Field guess = st::textimport::fieldForHeading(m_table->header[column]);
            if (guess != Field::Ignore && !taken[static_cast<std::size_t>(guess)]) {
                taken[static_cast<std::size_t>(guess)] = true;
                use->setCurrentIndex(use->findData(static_cast<int>(guess)));
            }
        }
        connect(use, &QComboBox::currentIndexChanged, this, &DelimitedImportDialog::refresh);
        m_columns->setCellWidget(c, Use, use);
    }
    // The boxes are made anew each time: Tab reaches them after the table and before the buttons.
    QWidget* last = m_columns;
    for (int c = 0; c < n; ++c) {
        if (QComboBox* use = useBox(c)) {
            setTabOrder(last, use);
            last = use;
        }
    }
    setTabOrder(last, m_next);
    setTabOrder(m_next, m_cancel);
    refresh();
}

QComboBox* DelimitedImportDialog::useBox(int column) const { return qobject_cast<QComboBox*>(m_columns->cellWidget(column, Use)); }

std::vector<Field> DelimitedImportDialog::mapping() const {
    std::vector<Field> out;
    for (int c = 0; c < m_columns->rowCount(); ++c) {
        const QComboBox* use = useBox(c);
        out.push_back(use != nullptr ? static_cast<Field>(use->currentData().toInt()) : Field::Ignore);
    }
    return out;
}

void DelimitedImportDialog::refresh() {
    if (!m_table) {
        m_summary->clear();
        m_next->setEnabled(false);
        return;
    }
    const auto fields = mapping();
    const auto count = [&](Field f) { return std::count(fields.begin(), fields.end(), f); };
    QString why;
    for (const auto& [field, name] : std::initializer_list<std::pair<Field, QString>>{{Field::Name, tr("Name")}, {Field::Folder, tr("Folder")},
                                                                                      {Field::Protocol, tr("Protocol")}, {Field::Host, tr("Host")},
                                                                                      {Field::Port, tr("Port")}, {Field::Username, tr("User name")},
                                                                                      {Field::Description, tr("Notes")}}) {
        if (count(field) > 1 && why.isEmpty()) why = tr("More than one column is used as \"%1\".").arg(name);
    }
    if (why.isEmpty() && count(Field::Host) == 0) why = tr("Choose the column that holds the host.");
    m_problem->setText(why);
    m_problem->setVisible(!why.isEmpty());
    m_next->setEnabled(why.isEmpty() && !m_table->rows.empty());
    QStringList text{tr("%n row(s).", nullptr, static_cast<int>(m_table->rows.size()))};
    if (const auto secret = std::count(m_table->secret.begin(), m_table->secret.end(), true); secret > 0) {
        text << tr("%n column(s) with passwords or keys were dropped; passwords are never imported.", nullptr, static_cast<int>(secret));
    }
    if (!m_note.isEmpty()) text << m_note;
    m_summary->setText(text.join(QLatin1Char(' ')));
}

st::sessions::ImportBundle DelimitedImportDialog::bundle() const {
    if (!m_table) return {};
    st::sessions::ImportDefaults defaults;
    defaults.base = m_defaults;
    defaults.username = m_user->text().trimmed().toStdString();
    return st::sessions::bundleFromTable(*m_table, mapping(), defaults);
}

}  // namespace st::ui
