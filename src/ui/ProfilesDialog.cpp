#include "ui/ProfilesDialog.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFontComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSpinBox>
#include <QVBoxLayout>

#include "sessions/SessionManager.h"

namespace st::ui {

using namespace st::sessions;

namespace {
QString q(const std::string& s) { return QString::fromUtf8(s.data(), static_cast<qsizetype>(s.size())); }
std::string u8(const QString& s) { return s.toUtf8().toStdString(); }
}  // namespace

ProfilesDialog::ProfilesDialog(SessionManager& manager, QWidget* parent) : QDialog(parent), m_manager(manager) {
    setWindowTitle(tr("Terminal Profiles"));
    m_list = new QListWidget(this);
    m_name = new QLineEdit(this);
    m_font = new QFontComboBox(this);
    m_font->setFontFilters(QFontComboBox::MonospacedFonts);
    m_useDefaultFont = new QCheckBox(tr("Use the best installed monospace font"), this);
    m_size = new QDoubleSpinBox(this);
    m_size->setRange(4, 96);
    m_size->setSuffix(tr(" pt"));
    m_scrollback = new QSpinBox(this);
    m_scrollback->setRange(0, 10'000'000);
    m_scrollback->setSingleStep(10000);
    m_scrollback->setSuffix(tr(" lines"));
    m_copyOnSelect = new QCheckBox(tr("Copy text to the clipboard when it is selected"), this);
    m_scheme = new QComboBox(this);
    m_scheme->addItem(tr("Dark"), static_cast<int>(ColorScheme::Dark));
    m_scheme->addItem(tr("Light"), static_cast<int>(ColorScheme::Light));

    auto* form = new QFormLayout;
    form->addRow(tr("Name"), m_name);
    form->addRow(QString(), m_useDefaultFont);
    form->addRow(tr("Font"), m_font);
    form->addRow(tr("Size"), m_size);
    form->addRow(tr("Colors"), m_scheme);
    form->addRow(tr("Scrollback"), m_scrollback);
    form->addRow(QString(), m_copyOnSelect);

    m_save = new QPushButton(tr("Save"), this);
    auto* add = new QPushButton(tr("New"), this);
    m_delete = new QPushButton(tr("Delete"), this);
    m_makeDefault = new QPushButton(tr("Make default"), this);
    auto* actions = new QHBoxLayout;
    actions->addWidget(m_save);
    actions->addWidget(m_makeDefault);
    actions->addWidget(m_delete);
    auto* right = new QVBoxLayout;
    right->addLayout(form);
    right->addLayout(actions);
    right->addStretch();
    auto* listColumn = new QVBoxLayout;
    listColumn->addWidget(m_list);
    listColumn->addWidget(add);
    auto* main = new QHBoxLayout;
    main->addLayout(listColumn, 1);
    main->addLayout(right, 2);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::accept);
    auto* layout = new QVBoxLayout(this);
    layout->addLayout(main);
    layout->addWidget(buttons);

    connect(m_list, &QListWidget::currentItemChanged, this, [this](QListWidgetItem* item) {
        if (item != nullptr) showProfile(u8(item->data(Qt::UserRole).toString()));
    });
    connect(m_save, &QPushButton::clicked, this, &ProfilesDialog::saveCurrent);
    connect(add, &QPushButton::clicked, this, &ProfilesDialog::addProfile);
    connect(m_delete, &QPushButton::clicked, this, &ProfilesDialog::deleteCurrent);
    connect(m_makeDefault, &QPushButton::clicked, this, &ProfilesDialog::makeDefault);
    connect(m_useDefaultFont, &QCheckBox::toggled, m_font, &QWidget::setDisabled);
    resize(640, 360);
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
}

void ProfilesDialog::showProfile(const Id& id) {
    auto p = m_manager.getProfile(id);
    if (!p.ok()) return;
    m_current = id;
    const auto& v = p.value();
    m_name->setText(q(v.name));
    m_useDefaultFont->setChecked(v.fontFamily.empty());
    if (!v.fontFamily.empty()) m_font->setCurrentFont(QFont(q(v.fontFamily)));
    m_size->setValue(v.fontPointSize);
    m_scrollback->setValue(static_cast<int>(v.scrollbackLines));
    m_copyOnSelect->setChecked(v.copyOnSelect);
    m_scheme->setCurrentIndex(m_scheme->findData(static_cast<int>(v.colorScheme)));
    m_delete->setEnabled(id != m_default && id != kDefaultProfileId);
    m_makeDefault->setEnabled(id != m_default);
}

void ProfilesDialog::saveCurrent() {
    auto existing = m_manager.getProfile(m_current);
    if (!existing.ok()) {
        report(existing.error().message);
        return;
    }
    TerminalProfile p = existing.value();
    p.name = u8(m_name->text());
    p.fontFamily = m_useDefaultFont->isChecked() ? std::string() : u8(m_font->currentFont().family());
    p.fontPointSize = m_size->value();
    p.scrollbackLines = m_scrollback->value();
    p.copyOnSelect = m_copyOnSelect->isChecked();
    p.colorScheme = static_cast<ColorScheme>(m_scheme->currentData().toInt());
    if (auto st = m_manager.updateProfile(p); !st.ok()) {
        report(st.error().message);
        return;
    }
    reload(m_current);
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
