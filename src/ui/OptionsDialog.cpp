#include "ui/OptionsDialog.h"

#include "ui/ThemeColors.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <algorithm>
#include <QVBoxLayout>
#include <utility>

#include "sessions/SessionManager.h"

namespace st::ui {

using sessions::LocalShellKind;

namespace {

enum Startup { LocalShell = 0, Empty = 1, Restore = 2 };

int startupIndex(const sessions::ApplicationSettings& a) {
    if (a.restoreWorkspaceAtStartup) return Restore;
    return a.openLocalShellAtStartup ? LocalShell : Empty;
}

QWidget* folderRow(QWidget* parent, QLineEdit* edit, const QString& title) {
    auto* row = new QWidget(parent);
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(edit, 1);
    auto* browse = new QPushButton(OptionsDialog::tr("Browse..."), row);
    layout->addWidget(browse);
    QObject::connect(browse, &QPushButton::clicked, row, [row, edit, title] {
        const QString chosen = QFileDialog::getExistingDirectory(row, title, edit->text());
        if (!chosen.isEmpty()) edit->setText(QDir::toNativeSeparators(chosen));
    });
    return row;
}

}  // namespace

OptionsDialog::OptionsDialog(const app::UiOptions& current, sessions::SessionManager* manager, QWidget* parent)
    : QDialog(parent), m_manager(manager) {
    setWindowTitle(tr("Options"));
    // The settings scroll when the screen is too small for all groups (Phase 12: 569 device-independent pixels high,
    // a 1366x768 screen at 150 % has 425); the problems line and the buttons stay visible.
    auto* outer = new QVBoxLayout(this);
    auto* area = new QScrollArea(this);
    area->setFrameShape(QFrame::NoFrame);
    area->setFocusPolicy(Qt::NoFocus);  // the fields inside take focus, not the area
    area->setWidgetResizable(true);
    area->setSizeAdjustPolicy(QAbstractScrollArea::AdjustToContents);  // full size where the screen allows
    auto* content = new QWidget(area);
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(0, 0, 0, 0);
    area->setWidget(content);
    outer->addWidget(area, 1);

    auto* startupGroup = new QGroupBox(tr("Startup and new terminals"), content);
    auto* startupForm = new QFormLayout(startupGroup);
    m_startup = new QComboBox(startupGroup);
    m_startup->addItem(tr("Open a local terminal"), LocalShell);
    m_startup->addItem(tr("Empty workspace"), Empty);
    m_startup->addItem(tr("Restore previous workspace"), Restore);
    startupForm->addRow(tr("&When SecureTerminal starts:"), m_startup);
    m_shell = new QComboBox(startupGroup);
    m_shell->addItem(tr("Automatic (first available)"), static_cast<int>(LocalShellKind::Default));
    m_shell->addItem(tr("Command Prompt (cmd)"), static_cast<int>(LocalShellKind::Cmd));
    m_shell->addItem(tr("Windows PowerShell"), static_cast<int>(LocalShellKind::WindowsPowerShell));
    m_shell->addItem(tr("PowerShell 7 (pwsh)"), static_cast<int>(LocalShellKind::PowerShell));
    startupForm->addRow(tr("Default &shell:"), m_shell);
    m_profile = new QComboBox(startupGroup);
    startupForm->addRow(tr("Default terminal &profile:"), m_profile);
    layout->addWidget(startupGroup);

    auto* transferGroup = new QGroupBox(tr("File transfers in the terminal (X/Y/ZMODEM)"), content);
    auto* transferForm = new QFormLayout(transferGroup);
    m_zmodem = new QCheckBox(tr("Offer a ZMODEM transfer when sz or rz starts in a pane"), transferGroup);
    transferForm->addRow(m_zmodem);
    m_download = new QLineEdit(transferGroup);
    m_download->setPlaceholderText(tr("(ask, starting in the dialog's usual folder)"));
    transferForm->addRow(tr("&Download folder:"), folderRow(transferGroup, m_download, tr("Download folder")));
    transferForm->addRow(new QLabel(tr("Every received file is still confirmed by name before it is written."), transferGroup));
    layout->addWidget(transferGroup);

    // Phase 12: "Edit" in the SFTP browser.
    auto* editGroup = new QGroupBox(tr("Editing remote files (SFTP)"), content);
    auto* editForm = new QFormLayout(editGroup);
    m_editor = new QLineEdit(editGroup);
    m_editor->setPlaceholderText(tr("(the program that opens .txt files)"));
    m_editor->setAccessibleName(tr("Editor for remote files"));
    auto* editorRow = new QWidget(editGroup);
    auto* editorLayout = new QHBoxLayout(editorRow);
    editorLayout->setContentsMargins(0, 0, 0, 0);
    editorLayout->addWidget(m_editor, 1);
    auto* editorBrowse = new QPushButton(tr("Browse..."), editorRow);
    editorLayout->addWidget(editorBrowse);
    connect(editorBrowse, &QPushButton::clicked, this, [this] {
        const QString chosen = QFileDialog::getOpenFileName(this, tr("Editor for remote files"), m_editor->text(), tr("Programs (*.exe)"));
        if (!chosen.isEmpty()) m_editor->setText(QDir::toNativeSeparators(chosen));
    });
    editForm->addRow(tr("&Editor for remote files:"), editorRow);
    if (auto* label = qobject_cast<QLabel*>(editForm->labelForField(editorRow))) label->setBuddy(m_editor);
    auto* editNote = new QLabel(tr("The program is started directly with the downloaded file as its only argument, never through a "
                                   "command shell."), editGroup);
    editNote->setWordWrap(true);
    editForm->addRow(editNote);
    layout->addWidget(editGroup);

    auto* lookGroup = new QGroupBox(tr("Appearance and tabs"), content);
    auto* lookForm = new QFormLayout(lookGroup);
    m_theme = new QComboBox(lookGroup);
    m_theme->addItem(tr("Follow Windows"), QStringLiteral("system"));
    m_theme->addItem(tr("Light"), QStringLiteral("light"));
    m_theme->addItem(tr("Dark"), QStringLiteral("dark"));
    m_theme->setToolTip(tr("Menus, panels and dialogs. The colours of a terminal come from its profile."));
    lookForm->addRow(tr("T&heme:"), m_theme);
    m_idle = new QSpinBox(lookGroup);
    m_idle->setRange(0, 24 * 60);
    m_idle->setSuffix(tr(" minutes"));
    m_idle->setSpecialValueText(tr("never"));
    m_idle->setToolTip(tr("A connected tab without output for this long shows a clock"));
    lookForm->addRow(tr("Mark a tab as &idle after:"), m_idle);
    layout->addWidget(lookGroup);

    auto* viewGroup = new QGroupBox(tr("Window and logging"), content);
    auto* viewForm = new QFormLayout(viewGroup);
    m_buttonBar = new QCheckBox(tr("Show the button bar"), viewGroup);
    viewForm->addRow(m_buttonBar);
    m_connectBar = new QCheckBox(tr("Show the connect bar"), viewGroup);
    viewForm->addRow(m_connectBar);
    m_recent = new QCheckBox(tr("Remember recent connections (File > Recent Connections)"), viewGroup);
    m_recent->setToolTip(tr("Host, port and user name of Quick Connect targets, never a password. Switching this off deletes the list."));
    viewForm->addRow(m_recent);
    m_trayMinimize = new QCheckBox(tr("Minimise to the notification area"), viewGroup);
    viewForm->addRow(m_trayMinimize);
    m_trayClose = new QCheckBox(tr("Closing the last window keeps SecureTerminal in the notification area"), viewGroup);
    m_trayClose->setToolTip(tr("Connections go on. File > Exit ends the application."));
    viewForm->addRow(m_trayClose);
    m_padding = new QSpinBox(viewGroup);
    m_padding->setRange(0, 32);
    m_padding->setSuffix(tr(" px"));
    m_padding->setToolTip(tr("Space between the terminal text and the edges of its pane"));
    viewForm->addRow(tr("&Terminal padding:"), m_padding);
    m_logFolder = new QLineEdit(viewGroup);
    m_logFolder->setPlaceholderText(QDir::toNativeSeparators(app::defaultTerminalLogFolder()));
    viewForm->addRow(tr("Terminal &log folder:"), folderRow(viewGroup, m_logFolder, tr("Terminal log folder")));
    m_logLevel = new QComboBox(viewGroup);
    const std::pair<log::Level, QString> levels[] = {{log::Level::Trace, tr("Trace")},     {log::Level::Debug, tr("Debug")},
                                                     {log::Level::Info, tr("Info")},       {log::Level::Warning, tr("Warning")},
                                                     {log::Level::Error, tr("Error")},     {log::Level::Critical, tr("Critical")}};
    for (const auto& [level, name] : levels) m_logLevel->addItem(name, static_cast<int>(level));
    viewForm->addRow(tr("&Application log level:"), m_logLevel);
    viewForm->addRow(new QLabel(tr("The application log never contains typed input or secrets; terminal logs can (they record "
                                   "what the server sends)."),
                                viewGroup));
    layout->addWidget(viewGroup);

    auto* confirmGroup = new QGroupBox(tr("Confirmations"), content);
    auto* confirmLayout = new QVBoxLayout(confirmGroup);
    m_paste = new QCheckBox(tr("Ask before pasting more than one line"), confirmGroup);
    m_broadcast = new QCheckBox(tr("Warn before broadcast input is switched on"), confirmGroup);
    confirmLayout->addWidget(m_paste);
    confirmLayout->addWidget(m_broadcast);
    confirmLayout->addWidget(new QLabel(tr("Always asked, not configurable: unknown or changed host keys, sending a saved password "
                                           "over an unencrypted connection, opening links, receiving files."),
                                        confirmGroup));
    for (QLabel* l : findChildren<QLabel*>()) l->setWordWrap(true);
    layout->addWidget(confirmGroup);

    m_problems = new QLabel(this);
    m_problems->setObjectName(QStringLiteral("optionsProblems"));
    m_problems->setWordWrap(true);
    setTextTone(m_problems, TextTone::Error);
    m_problems->setVisible(false);
    outer->addWidget(m_problems);

    m_buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel | QDialogButtonBox::Apply |
                                         QDialogButtonBox::RestoreDefaults,
                                     this);
    outer->addWidget(m_buttons);
    connect(m_buttons, &QDialogButtonBox::accepted, this, [this] {
        if (apply()) accept();
    });
    connect(m_buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(m_buttons->button(QDialogButtonBox::Apply), &QPushButton::clicked, this, [this] { (void)apply(); });
    connect(m_buttons->button(QDialogButtonBox::RestoreDefaults), &QPushButton::clicked, this, [this] { setValues(defaults()); });

    Values initial;
    initial.ui = current;
    if (m_manager != nullptr) {
        if (auto profiles = m_manager->listProfiles(); profiles.ok()) {
            for (const auto& p : profiles.value()) m_profile->addItem(QString::fromStdString(p.name), QString::fromStdString(p.id));
        }
        if (auto a = m_manager->applicationSettings(); a.ok()) {
            m_loadedApp = a.value();
            initial.app = m_loadedApp;
        }
    }
    for (QWidget* w : {static_cast<QWidget*>(m_startup), static_cast<QWidget*>(m_shell), static_cast<QWidget*>(m_profile)}) {
        w->setEnabled(initial.app.has_value());
    }
    setValues(initial);
    for (QCheckBox* c : {m_zmodem, m_buttonBar, m_paste, m_broadcast}) connect(c, &QCheckBox::toggled, this, &OptionsDialog::revalidate);
    for (QLineEdit* e : {m_download, m_logFolder, m_editor}) connect(e, &QLineEdit::textChanged, this, &OptionsDialog::revalidate);
    connect(m_padding, qOverload<int>(&QSpinBox::valueChanged), this, &OptionsDialog::revalidate);
    for (QComboBox* b : {m_startup, m_shell, m_profile, m_logLevel}) {
        connect(b, &QComboBox::currentIndexChanged, this, &OptionsDialog::revalidate);
    }
    revalidate();
    // Open wide enough that the labels do not wrap and tall enough that nothing scrolls, where the screen allows
    // (Phase 12 gallery: the scroll area's own size hint opened it 372 pixels wide, with a scroll bar on a screen that
    // had room); a smaller screen shrinks it when shown (DialogRules) and the settings scroll.
    const int width = std::max(640, content->sizeHint().width() + 40);
    const int contentHeight = content->hasHeightForWidth() ? content->heightForWidth(width - 40) : content->sizeHint().height();
    resize(width, contentHeight + m_buttons->sizeHint().height() + 48);
}

OptionsDialog::Values OptionsDialog::defaults() {
    Values v;
    v.app = sessions::ApplicationSettings{};
    return v;
}

void OptionsDialog::setValues(const Values& v) {
    m_zmodem->setChecked(v.ui.zmodemAutoDetect);
    m_download->setText(QDir::toNativeSeparators(v.ui.downloadFolder));
    m_buttonBar->setChecked(v.ui.buttonBarVisible);
    m_logFolder->setText(QDir::toNativeSeparators(v.ui.terminalLogFolder));
    m_editor->setText(QDir::toNativeSeparators(v.ui.remoteEditor));
    m_logLevel->setCurrentIndex(m_logLevel->findData(static_cast<int>(v.ui.logLevel)));
    m_paste->setChecked(v.ui.confirmMultilinePaste);
    m_broadcast->setChecked(v.ui.warnBeforeBroadcast);
    m_padding->setValue(v.ui.terminalPadding);
    m_theme->setCurrentIndex(std::max(0, m_theme->findData(v.ui.theme)));
    m_idle->setValue(v.ui.idleMinutes);
    m_connectBar->setChecked(v.ui.connectBarVisible);
    m_recent->setChecked(v.ui.rememberRecent);
    m_trayMinimize->setChecked(v.ui.minimizeToTray);
    m_trayClose->setChecked(v.ui.closeToTray);
    if (v.app && m_manager != nullptr) {
        m_startup->setCurrentIndex(startupIndex(*v.app));
        const int shell = m_shell->findData(static_cast<int>(v.app->defaultLocalShell));
        m_shell->setCurrentIndex(shell >= 0 ? shell : 0);  // a custom executable stays as it is (not offered here)
        const int profile = m_profile->findData(QString::fromStdString(v.app->defaultProfileId));
        if (profile >= 0) m_profile->setCurrentIndex(profile);
    }
    revalidate();
}

OptionsDialog::Values OptionsDialog::values() const {
    Values v;
    v.ui.zmodemAutoDetect = m_zmodem->isChecked();
    v.ui.downloadFolder = QDir::fromNativeSeparators(m_download->text().trimmed());
    v.ui.buttonBarVisible = m_buttonBar->isChecked();
    v.ui.terminalLogFolder = QDir::fromNativeSeparators(m_logFolder->text().trimmed());
    v.ui.remoteEditor = QDir::fromNativeSeparators(m_editor->text().trimmed());
    v.ui.logLevel = static_cast<log::Level>(m_logLevel->currentData().toInt());
    v.ui.confirmMultilinePaste = m_paste->isChecked();
    v.ui.warnBeforeBroadcast = m_broadcast->isChecked();
    v.ui.terminalPadding = m_padding->value();
    v.ui.theme = m_theme->currentData().toString();
    v.ui.idleMinutes = m_idle->value();
    v.ui.connectBarVisible = m_connectBar->isChecked();
    v.ui.rememberRecent = m_recent->isChecked();
    v.ui.minimizeToTray = m_trayMinimize->isChecked();
    v.ui.closeToTray = m_trayClose->isChecked();
    if (m_manager != nullptr && m_startup->isEnabled()) {
        sessions::ApplicationSettings a = m_loadedApp;
        const int startup = m_startup->currentData().toInt();
        a.openLocalShellAtStartup = startup != Empty;
        a.restoreWorkspaceAtStartup = startup == Restore;
        const auto shell = static_cast<LocalShellKind>(m_shell->currentData().toInt());
        if (!(m_loadedApp.defaultLocalShell == LocalShellKind::Custom && shell == LocalShellKind::Default)) a.defaultLocalShell = shell;
        if (m_profile->currentIndex() >= 0) a.defaultProfileId = m_profile->currentData().toString().toStdString();
        v.app = a;
    }
    return v;
}

QStringList OptionsDialog::problems() const {
    QStringList out = app::validate(values().ui);
    if (m_manager != nullptr && m_startup->isEnabled() && m_profile->currentIndex() < 0) out << tr("Choose a default terminal profile.");
    return out;
}

void OptionsDialog::revalidate() {
    const QStringList p = problems();
    m_problems->setText(p.join(QLatin1Char('\n')));
    m_problems->setVisible(!p.isEmpty());
    m_buttons->button(QDialogButtonBox::Ok)->setEnabled(p.isEmpty());
    m_buttons->button(QDialogButtonBox::Apply)->setEnabled(p.isEmpty());
}

bool OptionsDialog::apply() {
    m_error.clear();
    const QStringList p = problems();
    if (!p.isEmpty()) {
        m_error = p.join(QLatin1Char(' '));
        return false;
    }
    const Values v = values();
    if (v.app && m_manager != nullptr && !(*v.app == m_loadedApp)) {
        if (auto status = m_manager->updateApplicationSettings(*v.app); !status.ok()) {
            m_error = QString::fromStdString(status.error().message);
            m_problems->setText(m_error);
            m_problems->setVisible(true);
            return false;
        }
        m_loadedApp = *v.app;
    }
    emit applied(v);  // MainWindow stores the settings.ini part and applies everything at once
    return true;
}

}  // namespace st::ui
