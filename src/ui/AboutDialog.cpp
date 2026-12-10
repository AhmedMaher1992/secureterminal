#include "ui/AboutDialog.h"

#include <algorithm>
#include <QApplication>
#include <QClipboard>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>

#include "app/AppPaths.h"
#include "app/Version.h"
#include "storage/Database.h"

#ifdef ST_HAVE_SSH
#include <libssh/libssh.h>
#endif

namespace st::ui {

std::vector<std::pair<QString, QString>> AboutDialog::facts() {
    const auto paths = app::AppPaths::resolve();
#ifdef NDEBUG
    const QString config = QStringLiteral("Release");
#else
    const QString config = QStringLiteral("Debug");
#endif
    std::vector<std::pair<QString, QString>> out;
    out.emplace_back(tr("Version"), QStringLiteral(ST_VERSION_FULL));
    out.emplace_back(tr("Build"), QStringLiteral("%1, commit %2, %3, x64").arg(config, QStringLiteral(ST_BUILD_COMMIT), QStringLiteral(ST_COMPILER)));
    out.emplace_back(tr("Qt"), QStringLiteral("%1 (built against %2)").arg(QString::fromLatin1(qVersion()), QStringLiteral(QT_VERSION_STR)));
#ifdef ST_HAVE_SSH
    out.emplace_back(tr("libssh"), QString::fromLatin1(ssh_version(0)));
#else
    out.emplace_back(tr("libssh"), tr("not included in this build (no SSH)"));
#endif
#ifdef ST_MBEDTLS_VERSION
    out.emplace_back(tr("mbedTLS"), QStringLiteral(ST_MBEDTLS_VERSION " (inside ssh.dll)"));
#endif
    out.emplace_back(tr("SQLite"), QString::fromStdString(storage::Database::sqliteVersion()));
    out.emplace_back(tr("Data folder"), QDir::toNativeSeparators(paths.dataDir));
    out.emplace_back(tr("Settings"), QDir::toNativeSeparators(paths.settingsFile()));
    out.emplace_back(tr("Log folder"), QDir::toNativeSeparators(paths.logDir));
    out.emplace_back(tr("Program folder"), QDir::toNativeSeparators(QCoreApplication::applicationDirPath()));
    return out;
}

QString AboutDialog::factsText() {
    QString text = QStringLiteral("SecureTerminal\n");
    for (const auto& [name, value] : facts()) text += name + QStringLiteral(": ") + value + QLatin1Char('\n');
    return text;
}

QString AboutDialog::noticesPath() {
    const QString installed = QCoreApplication::applicationDirPath() + QStringLiteral("/THIRD-PARTY-NOTICES.txt");
    return QFileInfo::exists(installed) ? installed : QString();
}

AboutDialog::AboutDialog(QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("About SecureTerminal"));
    auto* layout = new QVBoxLayout(this);
    auto* title = new QLabel(tr("<h2>SecureTerminal %1</h2><p>A terminal and SSH client for Windows. MIT License.</p>")
                                 .arg(QStringLiteral(ST_VERSION_FULL)),
                             this);
    layout->addWidget(title);
    auto* form = new QFormLayout;
    for (const auto& [name, value] : facts()) {
        auto* v = new QLabel(value, this);
        v->setTextInteractionFlags(Qt::TextSelectableByMouse);
        v->setWordWrap(true);
        // Wide enough for the longest value (Phase 12 gallery: in a 355-pixel dialog word wrap broke "C:" from the rest
        // of every folder); a small screen still wraps.
        m_widestValue = std::max(m_widestValue, v->fontMetrics().horizontalAdvance(value));
        form->addRow(name + QLatin1Char(':'), v);
    }
    layout->addLayout(form);
    layout->addWidget(new QLabel(tr("Qt and libssh are used under the GNU LGPL as separate DLLs that you may replace. "
                                    "Third-Party Notices lists every component, its licence and how the LGPL terms are met."),
                                 this));
    layout->itemAt(layout->count() - 1)->widget()->setProperty("wordWrap", true);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    auto* copy = buttons->addButton(tr("&Copy"), QDialogButtonBox::ActionRole);
    m_notices = buttons->addButton(tr("Third-Party &Notices..."), QDialogButtonBox::ActionRole);
    m_notices->setEnabled(!noticesPath().isEmpty());
    connect(copy, &QPushButton::clicked, this, [] { QApplication::clipboard()->setText(factsText()); });
    connect(m_notices, &QPushButton::clicked, this, [this] {
        // Shown inside the application (read-only), never handed to another program.
        QFile f(noticesPath());
        if (!f.open(QIODevice::ReadOnly)) {
            QMessageBox::warning(this, tr("Third-Party Notices"), tr("THIRD-PARTY-NOTICES.txt could not be read."));
            return;
        }
        QDialog viewer(this);
        viewer.setWindowTitle(tr("Third-Party Notices"));
        viewer.resize(860, 640);
        auto* l = new QVBoxLayout(&viewer);
        auto* text = new QPlainTextEdit(&viewer);
        text->setAccessibleName(tr("Third-party notices"));
        text->setReadOnly(true);
        text->setLineWrapMode(QPlainTextEdit::NoWrap);
        text->setPlainText(QString::fromUtf8(f.read(8 * 1024 * 1024)));
        l->addWidget(text);
        auto* close = new QDialogButtonBox(QDialogButtonBox::Close, &viewer);
        connect(close, &QDialogButtonBox::rejected, &viewer, &QDialog::reject);
        l->addWidget(close);
        viewer.exec();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
    // The label column, the widest value and the margins; capped, and shrunk on a smaller screen (DialogRules).
    const int width = std::min(900, m_widestValue + fontMetrics().horizontalAdvance(tr("Program folder:")) + 80);
    resize(width, layout->hasHeightForWidth() ? layout->totalHeightForWidth(width) : sizeHint().height());
}

}  // namespace st::ui
