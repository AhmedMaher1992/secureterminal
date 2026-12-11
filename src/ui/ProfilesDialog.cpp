#include "ui/ProfilesDialog.h"
#include "ui/terminal/TerminalFont.h"

#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFontComboBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QHeaderView>
#include <QVBoxLayout>

#include "sessions/SessionManager.h"
#include "sessions/Validation.h"
#include "ui/ActiveTerminal.h"

namespace st::ui {

using namespace st::sessions;

namespace {
QString q(const std::string& s) { return QString::fromUtf8(s.data(), static_cast<qsizetype>(s.size())); }
std::string u8(const QString& s) { return s.toUtf8().toStdString(); }

const char* const kCustomNames[kCustomPaletteSize] = {
    "Foreground", "Background", "Cursor", "Selection", "Black", "Red", "Green", "Yellow", "Blue", "Magenta", "Cyan", "White",
    "Bright black", "Bright red", "Bright green", "Bright yellow", "Bright blue", "Bright magenta", "Bright cyan", "Bright white"};
}  // namespace

ProfilesDialog::ProfilesDialog(SessionManager& manager, QWidget* parent) : QDialog(parent), m_manager(manager) {
    setWindowTitle(tr("Terminal Profiles"));
    m_list = new QListWidget(this);
    m_list->setAccessibleName(tr("Profiles"));  // Phase 12: no label names it
    auto* tabs = new QTabWidget(this);

    // ---------------------------------------------------------------- appearance
    auto* appearance = new QWidget(tabs);
    m_name = new QLineEdit(appearance);
    m_font = new QFontComboBox(appearance);
    m_font->setFontFilters(QFontComboBox::MonospacedFonts);
    m_useDefaultFont = new QCheckBox(tr("Use the best installed monospace font"), appearance);
    m_size = new QDoubleSpinBox(appearance);
    m_size->setRange(4, 96);
    m_size->setSuffix(tr(" pt"));
    m_scheme = new QComboBox(appearance);
    m_scheme->setObjectName(QStringLiteral("scheme"));
    m_scheme->addItem(tr("Dark"), static_cast<int>(ColorScheme::Dark));
    m_scheme->addItem(tr("Light"), static_cast<int>(ColorScheme::Light));
    m_scheme->addItem(tr("Solarized Dark"), static_cast<int>(ColorScheme::SolarizedDark));
    m_scheme->addItem(tr("Solarized Light"), static_cast<int>(ColorScheme::SolarizedLight));
    m_scheme->addItem(tr("High Contrast"), static_cast<int>(ColorScheme::HighContrast));
    m_scheme->addItem(tr("Custom"), static_cast<int>(ColorScheme::Custom));
    m_customBox = new QWidget(appearance);
    auto* grid = new QGridLayout(m_customBox);
    grid->setContentsMargins(0, 0, 0, 0);
    for (int i = 0; i < kCustomPaletteSize; ++i) {
        auto* b = new QPushButton(m_customBox);
        b->setToolTip(tr(kCustomNames[i]));
        b->setAccessibleName(tr(kCustomNames[i]));  // Phase 13: a colour swatch has no text of its own
        b->setFixedSize(28, 22);
        grid->addWidget(b, i < 4 ? 0 : (i < 12 ? 1 : 2), i < 4 ? i : (i - 4) % 8);
        connect(b, &QPushButton::clicked, this, [this, i] {
            const QColor chosen = QColorDialog::getColor(QColor::fromRgb(m_custom[static_cast<std::size_t>(i)]), this, tr(kCustomNames[i]));
            if (chosen.isValid()) {
                m_custom[static_cast<std::size_t>(i)] = chosen.rgb() & 0xFFFFFFu;
                refreshCustomButtons();
            }
        });
        m_customButtons[static_cast<std::size_t>(i)] = b;
    }
    m_cursorShape = new QComboBox(appearance);
    m_cursorShape->setObjectName(QStringLiteral("cursorShape"));
    m_cursorShape->addItem(tr("Block"), static_cast<int>(CursorShape::Block));
    m_cursorShape->addItem(tr("Underline"), static_cast<int>(CursorShape::Underline));
    m_cursorShape->addItem(tr("Bar"), static_cast<int>(CursorShape::Bar));
    m_cursorBlink = new QCheckBox(tr("Blink"), appearance);
    m_cursorBlink->setObjectName(QStringLiteral("cursorBlink"));
    auto* cursorRow = new QHBoxLayout;
    cursorRow->addWidget(m_cursorShape, 1);
    cursorRow->addWidget(m_cursorBlink);
    auto* appearanceForm = new QFormLayout(appearance);
    appearanceForm->addRow(tr("Name"), m_name);
    appearanceForm->addRow(QString(), m_useDefaultFont);
    appearanceForm->addRow(tr("Font"), m_font);
    if (m_font->lineEdit() != nullptr) m_font->lineEdit()->setAccessibleName(tr("Font"));  // Phase 13: UI Automation
    appearanceForm->addRow(tr("Size"), m_size);
    appearanceForm->addRow(tr("Colors"), m_scheme);
    appearanceForm->addRow(tr("Custom colors"), m_customBox);
    appearanceForm->addRow(tr("Cursor"), cursorRow);
    auto* cursorNote = new QLabel(tr("Programs can still change the cursor (DECSCUSR); this is the style a reset returns to."), appearance);
    cursorNote->setWordWrap(true);
    appearanceForm->addRow(QString(), cursorNote);
    tabs->addTab(appearance, tr("Appearance"));

    // ---------------------------------------------------------------- terminal
    auto* terminal = new QWidget(tabs);
    m_scrollback = new QSpinBox(terminal);
    m_scrollback->setRange(0, 10'000'000);
    m_scrollback->setSingleStep(10000);
    m_scrollback->setSuffix(tr(" lines"));
    m_copyOnSelect = new QCheckBox(tr("Copy text to the clipboard when it is selected"), terminal);
    m_bell = new QComboBox(terminal);
    m_bell->setObjectName(QStringLiteral("bell"));
    m_bell->addItem(tr("Flash the terminal (visual)"), static_cast<int>(BellMode::Visual));
    m_bell->addItem(tr("System sound (audible)"), static_cast<int>(BellMode::Audible));
    m_bell->addItem(tr("Ignore"), static_cast<int>(BellMode::None));
    m_terminalType = new QComboBox(terminal);
    m_terminalType->setObjectName(QStringLiteral("terminalType"));
    for (const char* t : kTerminalTypes) m_terminalType->addItem(QString::fromLatin1(t), QString::fromLatin1(t));
    auto* terminalForm = new QFormLayout(terminal);
    terminalForm->addRow(tr("Scrollback"), m_scrollback);
    terminalForm->addRow(QString(), m_copyOnSelect);
    terminalForm->addRow(tr("Bell"), m_bell);
    terminalForm->addRow(tr("Terminal type (TERM)"), m_terminalType);
    auto* termNote = new QLabel(tr("Used for local shells and Quick Connect. Saved SSH sessions keep their own terminal type."), terminal);
    termNote->setWordWrap(true);
    terminalForm->addRow(QString(), termNote);
    tabs->addTab(terminal, tr("Terminal"));

    // ---------------------------------------------------------------- logging
    auto* logging = new QWidget(tabs);
    m_logAuto = new QCheckBox(tr("Start logging automatically when the connection opens"), logging);
    m_logFormat = new QComboBox(logging);
    m_logFormat->setObjectName(QStringLiteral("logFormat"));
    m_logFormat->addItem(tr("Raw output (escape sequences included)"), static_cast<int>(LogFormat::Raw));
    m_logFormat->addItem(tr("Plain-text transcript"), static_cast<int>(LogFormat::PlainText));
    m_logTimestamps = new QCheckBox(tr("Prefix each line with the local time (plain text)"), logging);
    m_logTimestamps->setObjectName(QStringLiteral("logTimestamps"));
    m_logDirectory = new QLineEdit(logging);
    m_logDirectory->setPlaceholderText(tr("Documents\\SecureTerminalLogs"));
    auto* browse = new QPushButton(tr("Browse..."), logging);
    auto* dirRow = new QHBoxLayout;
    dirRow->addWidget(m_logDirectory, 1);
    dirRow->addWidget(browse);
    m_logTemplate = new QLineEdit(logging);
    m_logTemplate->setObjectName(QStringLiteral("logTemplate"));
    auto* logForm = new QFormLayout(logging);
    logForm->addRow(QString(), m_logAuto);
    logForm->addRow(tr("Format"), m_logFormat);
    logForm->addRow(QString(), m_logTimestamps);
    logForm->addRow(tr("Folder"), dirRow);
    logForm->addRow(tr("File name"), m_logTemplate);
    auto* templateHelp = new QLabel(tr("%S session, %H host, %Y year, %M month, %D day, %h hour, %m minute, %s second. "
                                       "Existing files are never overwritten."),
                                    logging);
    templateHelp->setWordWrap(true);
    logForm->addRow(QString(), templateHelp);
    tabs->addTab(logging, tr("Logging"));

    // ---- Highlighting and links
    auto* marks = new QWidget(this);
    auto* marksLayout = new QVBoxLayout(marks);
    m_links = new QCheckBox(tr("Links: Ctrl+hover underlines http/https addresses and OSC 8 links; Ctrl+click asks before opening"), marks);
    m_links->setObjectName(QStringLiteral("linksEnabled"));
    marksLayout->addWidget(m_links);
    auto* hlNote = new QLabel(tr("Highlighting rules colour matching text on screen when it is drawn; they never run commands. "
                                 "Later rules win where rules overlap. Slow regular expressions are rejected."),
                              marks);
    hlNote->setWordWrap(true);
    marksLayout->addWidget(hlNote);
    m_highlights = new QTableWidget(0, 7, marks);
    m_highlights->setAccessibleName(tr("Highlighting rules"));  // Phase 12: no label names it
    m_highlights->setObjectName(QStringLiteral("highlightRules"));
    m_highlights->setHorizontalHeaderLabels({tr("Pattern"), tr("Regex"), tr("Match case"), tr("Colour"), tr("Bold"), tr("Underline"), tr("On")});
    m_highlights->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    // The other columns as wide as their headers (Phase 12 gallery: "Underline" and "On" were cut off).
    for (int c = 1; c < 7; ++c) m_highlights->horizontalHeader()->setSectionResizeMode(c, QHeaderView::ResizeToContents);
    marksLayout->addWidget(m_highlights, 1);
    auto* hlButtons = new QHBoxLayout;
    auto* addRule = new QPushButton(tr("Add rule"), marks);
    auto* removeRule = new QPushButton(tr("Remove"), marks);
    hlButtons->addWidget(addRule);
    hlButtons->addWidget(removeRule);
    hlButtons->addStretch();
    marksLayout->addLayout(hlButtons);
    connect(addRule, &QPushButton::clicked, this, [this] {
        st::sessions::HighlightRule r;
        r.pattern = "error";
        addHighlightRow(r);
    });
    connect(removeRule, &QPushButton::clicked, this, [this] {
        if (m_highlights->currentRow() >= 0) m_highlights->removeRow(m_highlights->currentRow());
    });
    tabs->addTab(marks, tr("Highlighting && links"));

    m_save = new QPushButton(tr("Save"), this);
    auto* add = new QPushButton(tr("New"), this);
    m_delete = new QPushButton(tr("Delete"), this);
    m_makeDefault = new QPushButton(tr("Make default"), this);
    auto* actions = new QHBoxLayout;
    actions->addWidget(m_save);
    actions->addWidget(m_makeDefault);
    actions->addWidget(m_delete);
    auto* right = new QVBoxLayout;
    right->addWidget(tabs);
    right->addLayout(actions);
    auto* listColumn = new QVBoxLayout;
    listColumn->addWidget(m_list);
    listColumn->addWidget(add);
    auto* main = new QHBoxLayout;
    main->addLayout(listColumn, 1);
    main->addLayout(right, 3);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::accept);
    auto* layout = new QVBoxLayout(this);
    layout->addLayout(main);
    layout->addWidget(buttons);

    connect(m_list, &QListWidget::currentItemChanged, this, [this](QListWidgetItem* item) {
        if (item != nullptr) showProfile(u8(item->data(Qt::UserRole).toString()));
    });
    connect(m_save, &QPushButton::clicked, this, [this] { saveCurrent(); });
    connect(add, &QPushButton::clicked, this, &ProfilesDialog::addProfile);
    connect(m_delete, &QPushButton::clicked, this, &ProfilesDialog::deleteCurrent);
    connect(m_makeDefault, &QPushButton::clicked, this, &ProfilesDialog::makeDefault);
    connect(m_useDefaultFont, &QCheckBox::toggled, m_font, &QWidget::setDisabled);
    connect(m_scheme, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) { onSchemeChanged(); });
    connect(m_logAuto, &QCheckBox::toggled, this, &ProfilesDialog::onAutoLogToggled);
    connect(m_logFormat, qOverload<int>(&QComboBox::currentIndexChanged), this,
            [this](int) { m_logTimestamps->setEnabled(m_logFormat->currentData().toInt() == static_cast<int>(LogFormat::PlainText)); });
    connect(browse, &QPushButton::clicked, this, [this] {
        const QString dir = QFileDialog::getExistingDirectory(this, tr("Log folder"), m_logDirectory->text());
        if (!dir.isEmpty()) m_logDirectory->setText(dir);
    });
    resize(820, 480);
    reload();
}

void ProfilesDialog::report(const std::string& message) { QMessageBox::warning(this, tr("Terminal Profiles"), q(message)); }

void ProfilesDialog::reload(const Id& select) {
    if (auto settings = m_manager.applicationSettings(); settings.ok()) m_default = settings.value().defaultProfileId;
    auto profiles = m_manager.listProfiles();
    if (!profiles.ok()) {
        report(profiles.error().message);
        return;
    }
    QSignalBlocker block(m_list);
    m_list->clear();
    int row = 0;
    int wanted = 0;
    for (const auto& p : profiles.value()) {
        auto* item = new QListWidgetItem(q(p.name) + (p.id == m_default ? tr("  (default)") : QString()), m_list);
        item->setData(Qt::UserRole, q(p.id));
        if (p.id == select || (select.empty() && p.id == m_current)) wanted = row;
        ++row;
    }
    block.unblock();
    m_list->setCurrentRow(wanted);
    if (m_list->currentItem() != nullptr) showProfile(u8(m_list->currentItem()->data(Qt::UserRole).toString()));
}

void ProfilesDialog::addHighlightRow(const st::sessions::HighlightRule& rule) {
    const int row = m_highlights->rowCount();
    m_highlights->insertRow(row);
    m_highlights->setItem(row, 0, new QTableWidgetItem(q(rule.pattern)));
    auto check = [](bool on) {
        auto* it = new QTableWidgetItem;
        it->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled);
        it->setCheckState(on ? Qt::Checked : Qt::Unchecked);
        return it;
    };
    m_highlights->setItem(row, 1, check(rule.regex));
    m_highlights->setItem(row, 2, check(rule.caseSensitive));
    auto* colour = new QTableWidgetItem(QColor::fromRgb(rule.color & 0xFFFFFF).name());
    colour->setForeground(QColor::fromRgb(rule.color & 0xFFFFFF));
    m_highlights->setItem(row, 3, colour);
    m_highlights->setItem(row, 4, check(rule.bold));
    m_highlights->setItem(row, 5, check(rule.underline));
    m_highlights->setItem(row, 6, check(rule.enabled));
}

void ProfilesDialog::showProfile(const Id& id) {
    auto p = m_manager.getProfile(id);
    if (!p.ok()) return;
    m_loading = true;
    m_current = id;
    m_loaded = p.value();
    const auto& v = m_loaded;
    m_name->setText(q(v.name));
    m_useDefaultFont->setChecked(v.fontFamily.empty());
    // With the automatic font the (disabled) box shows the font actually used, not the first one of the list (Phase 12
    // gallery: it showed the raster font "8514oem").
    m_font->setCurrentFont(QFont(v.fontFamily.empty() ? defaultMonospaceFamily() : q(v.fontFamily)));
    m_size->setValue(v.fontPointSize);
    m_scrollback->setValue(static_cast<int>(v.scrollbackLines));
    m_copyOnSelect->setChecked(v.copyOnSelect);
    m_custom = parseCustomPalette(v.customPalette).value_or(paletteFor(v).customColors());
    m_scheme->setCurrentIndex(m_scheme->findData(static_cast<int>(v.colorScheme)));
    m_cursorShape->setCurrentIndex(m_cursorShape->findData(static_cast<int>(v.cursorShape)));
    m_cursorBlink->setChecked(v.cursorBlink);
    m_bell->setCurrentIndex(m_bell->findData(static_cast<int>(v.bell)));
    m_terminalType->setCurrentIndex(m_terminalType->findData(q(v.terminalType)));
    m_logAuto->setChecked(v.logAutoStart);
    m_links->setChecked(v.linksEnabled);
    m_highlights->setRowCount(0);
    for (const auto& r : v.highlights) addHighlightRow(r);
    m_logFormat->setCurrentIndex(m_logFormat->findData(static_cast<int>(v.logFormat)));
    m_logTimestamps->setChecked(v.logTimestamps);
    m_logTimestamps->setEnabled(v.logFormat == LogFormat::PlainText);
    m_logDirectory->setText(q(v.logDirectory));
    m_logTemplate->setText(q(v.logFileTemplate));
    m_delete->setEnabled(id != m_default && id != kDefaultProfileId);
    m_makeDefault->setEnabled(id != m_default);
    onSchemeChanged();
    m_loading = false;
}

void ProfilesDialog::onSchemeChanged() {
    const auto scheme = static_cast<ColorScheme>(m_scheme->currentData().toInt());
    m_customBox->setEnabled(scheme == ColorScheme::Custom);
    if (!m_loading && scheme == ColorScheme::Custom && !parseCustomPalette(m_loaded.customPalette)) {
        // Start a new custom palette from the colours shown before the switch.
        TerminalProfile previous = m_loaded;
        m_custom = paletteFor(previous).customColors();
    }
    refreshCustomButtons();
}

void ProfilesDialog::refreshCustomButtons() {
    for (std::size_t i = 0; i < m_customButtons.size(); ++i) {
        const QColor c = QColor::fromRgb(m_custom[i]);
        m_customButtons[i]->setStyleSheet(QStringLiteral("background-color: %1; border: 1px solid #808080;").arg(c.name()));
    }
}

void ProfilesDialog::onAutoLogToggled(bool on) {
    if (m_loading || !on) return;
    const auto answer = QMessageBox::warning(
        this, tr("Automatic terminal logging"),
        tr("Every connection that uses this profile will be logged to disk without asking. Logs record what the server "
           "sends: echoed passwords, tokens, API keys, private data and server-generated secrets can end up in the files, "
           "which are not encrypted.\n\nEnable automatic logging for this profile?"),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (answer != QMessageBox::Yes) {
        QSignalBlocker block(m_logAuto);
        m_logAuto->setChecked(false);
    }
}

TerminalProfile ProfilesDialog::editedProfile() const {
    TerminalProfile p = m_loaded;
    p.name = u8(m_name->text());
    p.fontFamily = m_useDefaultFont->isChecked() ? std::string() : u8(m_font->currentFont().family());
    p.fontPointSize = m_size->value();
    p.scrollbackLines = m_scrollback->value();
    p.copyOnSelect = m_copyOnSelect->isChecked();
    p.colorScheme = static_cast<ColorScheme>(m_scheme->currentData().toInt());
    if (p.colorScheme == ColorScheme::Custom) p.customPalette = formatCustomPalette(m_custom);
    p.cursorShape = static_cast<CursorShape>(m_cursorShape->currentData().toInt());
    p.cursorBlink = m_cursorBlink->isChecked();
    p.bell = static_cast<BellMode>(m_bell->currentData().toInt());
    p.terminalType = u8(m_terminalType->currentData().toString());
    p.logAutoStart = m_logAuto->isChecked();
    p.logFormat = static_cast<LogFormat>(m_logFormat->currentData().toInt());
    p.logTimestamps = m_logTimestamps->isChecked();
    p.logDirectory = u8(m_logDirectory->text().trimmed());
    p.logFileTemplate = u8(m_logTemplate->text().trimmed());
    p.linksEnabled = m_links->isChecked();
    p.highlights.clear();
    for (int r = 0; r < m_highlights->rowCount(); ++r) {
        st::sessions::HighlightRule rule;
        rule.pattern = u8(m_highlights->item(r, 0)->text());
        rule.regex = m_highlights->item(r, 1)->checkState() == Qt::Checked;
        rule.caseSensitive = m_highlights->item(r, 2)->checkState() == Qt::Checked;
        const QColor c(m_highlights->item(r, 3)->text().trimmed());
        rule.color = c.isValid() ? (static_cast<std::uint32_t>(c.rgb()) & 0xFFFFFFu) : 0x1000000u;  // invalid: rejected on save
        rule.bold = m_highlights->item(r, 4)->checkState() == Qt::Checked;
        rule.underline = m_highlights->item(r, 5)->checkState() == Qt::Checked;
        rule.enabled = m_highlights->item(r, 6)->checkState() == Qt::Checked;
        p.highlights.push_back(std::move(rule));
    }
    return p;
}

bool ProfilesDialog::saveCurrent() {
    if (m_current.empty()) return false;
    const TerminalProfile p = editedProfile();
    if (auto st = m_manager.updateProfile(p); !st.ok()) {
        report(st.error().message);
        return false;
    }
    reload(m_current);
    return true;
}

void ProfilesDialog::addProfile() {
    TerminalProfile p;
    p.name = u8(tr("New profile"));
    for (int n = 2; !m_manager.createProfile(p).ok() && n < 100; ++n) {
        p.name = u8(tr("New profile %1").arg(n));
    }
    auto list = m_manager.listProfiles();
    if (list.ok()) {
        for (const auto& x : list.value()) {
            if (x.name == p.name) reload(x.id);
        }
    }
}

void ProfilesDialog::deleteCurrent() {
    if (QMessageBox::question(this, tr("Delete profile"), tr("Delete this profile? Sessions that use it fall back to the default profile."),
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
        return;
    }
    if (auto st = m_manager.deleteProfile(m_current); !st.ok()) {
        report(st.error().message);
        return;
    }
    m_current.clear();
    reload();
}

void ProfilesDialog::makeDefault() {
    auto settings = m_manager.applicationSettings();
    if (!settings.ok()) {
        report(settings.error().message);
        return;
    }
    ApplicationSettings s = settings.value();
    s.defaultProfileId = m_current;
    if (auto st = m_manager.updateApplicationSettings(s); !st.ok()) {
        report(st.error().message);
        return;
    }
    reload(m_current);
}

}  // namespace st::ui
