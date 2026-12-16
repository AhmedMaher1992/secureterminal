#include "ui/TextFileDialogs.h"

#include <QCoreApplication>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSpinBox>
#include <QThreadPool>
#include <QVBoxLayout>

#include "ui/SendPacingEditor.h"

namespace st::ui {

SendFileDialog::SendFileDialog(const QString& path, const QString& session, const FileSendOptions& start, QWidget* parent) : QDialog(parent), m_binary(start.binary) {
    setWindowTitle(m_binary ? tr("Send Binary File") : tr("Send Text File"));
    auto* layout = new QVBoxLayout(this);
    auto* what = new QLabel(m_binary ? tr("Every byte of this file is sent to \"%1\" as it is.").arg(session)
                                     : tr("This file is typed into \"%1\", line by line. A shell runs every line it gets.").arg(session),
                            this);
    what->setTextFormat(Qt::PlainText);
    what->setWordWrap(true);
    layout->addWidget(what);
    auto* form = new QFormLayout;
    auto* name = new QLabel(QDir::toNativeSeparators(path), this);
    name->setTextFormat(Qt::PlainText);
    name->setWordWrap(true);
    name->setTextInteractionFlags(Qt::TextSelectableByMouse);
    form->addRow(tr("File:"), name);
    m_size = new QLabel(tr("Reading ..."), this);
    form->addRow(tr("Size:"), m_size);
    m_lineEnd = new QComboBox(this);
    m_lineEnd->addItem(tr("Enter (CR), as if typed"), static_cast<int>(FileLineEnd::Enter));
    m_lineEnd->addItem(tr("CR LF"), static_cast<int>(FileLineEnd::CrLf));
    m_lineEnd->addItem(tr("LF"), static_cast<int>(FileLineEnd::Lf));
    m_lineEnd->addItem(tr("As they are in the file"), static_cast<int>(FileLineEnd::AsInFile));
    m_lineEnd->setCurrentIndex(std::max(0, m_lineEnd->findData(static_cast<int>(start.lineEnd))));
    m_lineEnd->setAccessibleName(tr("What a line end is sent as"));
    if (m_binary) m_lineEnd->hide();
    else form->addRow(tr("&Line ends:"), m_lineEnd);
    layout->addLayout(form);
    m_preview = new QPlainTextEdit(this);
    m_preview->setReadOnly(true);
    m_preview->setTabChangesFocus(true);
    m_preview->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_preview->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_preview->setAccessibleName(tr("The beginning of the file"));
    layout->addWidget(m_preview, 1);
    m_advice = new QLabel(this);
    m_advice->setWordWrap(true);
    m_advice->hide();
    layout->addWidget(m_advice);
    m_pacing = new SendPacingEditor(this);
    m_pacing->setPacing(start.pacing);
    if (m_binary) {
        for (QWidget* w : {static_cast<QWidget*>(m_pacing->lineDelay()), static_cast<QWidget*>(m_pacing->prompt())}) w->setEnabled(false);
    }
    layout->addWidget(m_pacing);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    m_send = buttons->addButton(tr("&Send"), QDialogButtonBox::AcceptRole);
    m_send->setAutoDefault(false);
    m_send->setEnabled(false);  // until the file was looked at
    buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
    connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
    resize(640, 560);
    QThreadPool::globalInstance()->start([path, self = QPointer<SendFileDialog>(this)] {
        const auto preview = FileSource::preview(path);
        QMetaObject::invokeMethod(qApp, [self, preview] {
            if (self) self->showPreview(preview);
        }, Qt::QueuedConnection);
    });
}

void SendFileDialog::showPreview(const FileSource::Preview& preview) {
    if (!preview.error.isEmpty()) {
        m_size->setText(tr("unknown"));
        m_advice->setText(tr("The file cannot be read: %1").arg(preview.error));
        m_advice->show();
        return;
    }
    const QString bytes = tr("%1 bytes").arg(QLocale().toString(preview.size));
    m_size->setText(preview.size < 1024 ? bytes : QStringLiteral("%1 (%2)").arg(QLocale().formattedDataSize(preview.size), bytes));
    m_preview->setPlainText(preview.firstLines);
    QString advice;
    if (preview.size == 0) advice = tr("The file is empty.");
    else if (!m_binary && !preview.text) advice = tr("This does not look like a text file. Send it with Send Binary File, or with ZMODEM if the other side has it.");
    m_advice->setText(advice);
    m_advice->setVisible(!advice.isEmpty());
    m_send->setEnabled(preview.size > 0);
}

FileSendOptions SendFileDialog::options() const {
    FileSendOptions o;
    o.binary = m_binary;
    o.lineEnd = static_cast<FileLineEnd>(m_lineEnd->currentData().toInt());
    o.pacing = m_pacing->pacing();
    if (m_binary) {
        o.pacing.lineDelayMs = 0;
        o.pacing.prompt.clear();
    }
    return o;
}

// ---------------------------------------------------------------------------------------------- receiving

ReceiveFileDialog::ReceiveFileDialog(const QString& path, const QString& session, QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("Receive into File"));
    auto* layout = new QVBoxLayout(this);
    auto* what = new QLabel(tr("What \"%1\" shows from now on is written into a file until you stop it. It can contain passwords or other secrets that "
                               "are shown on the screen.")
                                .arg(session),
                            this);
    what->setTextFormat(Qt::PlainText);
    what->setWordWrap(true);
    layout->addWidget(what);
    auto* form = new QFormLayout;
    auto* row = new QHBoxLayout;
    m_path = new QLineEdit(QDir::toNativeSeparators(path), this);
    m_path->setAccessibleName(tr("File"));
    auto* browse = new QPushButton(tr("&Browse..."), this);
    browse->setAutoDefault(false);
    row->addWidget(m_path, 1);
    row->addWidget(browse);
    auto* fileLabel = new QLabel(tr("&File:"), this);
    fileLabel->setBuddy(m_path);
    form->addRow(fileLabel, row);
    m_format = new QComboBox(this);
    m_format->addItem(tr("Plain text"));
    m_format->addItem(tr("Byte for byte, with colours and control sequences"));
    m_format->setAccessibleName(tr("How it is written"));
    form->addRow(tr("&Write as:"), m_format);
    layout->addLayout(form);
    layout->addStretch(1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    m_receive = buttons->addButton(tr("&Receive"), QDialogButtonBox::AcceptRole);
    m_receive->setDefault(true);
    connect(buttons, &QDialogButtonBox::accepted, this, &ReceiveFileDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);
    const auto refresh = [this] { m_receive->setEnabled(!m_path->text().trimmed().isEmpty()); };
    connect(m_path, &QLineEdit::textChanged, this, refresh);
    connect(browse, &QPushButton::clicked, this, [this] {
        // The question about replacing comes once, from accept().
        const QString chosen = QFileDialog::getSaveFileName(this, tr("Receive into File"), m_path->text(), tr("Text files (*.txt *.log);;All files (*)"), nullptr,
                                                            QFileDialog::DontConfirmOverwrite);
        if (!chosen.isEmpty()) m_path->setText(QDir::toNativeSeparators(chosen));
    });
    refresh();
    resize(560, sizeHint().height());
}

QString ReceiveFileDialog::path() const { return QDir::cleanPath(QDir::fromNativeSeparators(m_path->text().trimmed())); }
bool ReceiveFileDialog::plainText() const { return m_format->currentIndex() == 0; }

void ReceiveFileDialog::accept() {
    const QFileInfo target(path());
    const auto refuse = [this](const QString& why) { QMessageBox::warning(this, windowTitle(), why); };
    if (!target.isAbsolute()) return refuse(tr("Give the full path of the file."));
    if (target.isDir()) return refuse(tr("This is a folder. Add the name of the file."));
    if (!target.absoluteDir().exists()) return refuse(tr("The folder does not exist."));
    if (target.exists() && QMessageBox::question(this, windowTitle(), tr("\"%1\" exists. Replace it?").arg(target.fileName()), QMessageBox::Yes | QMessageBox::No,
                                                 QMessageBox::No) != QMessageBox::Yes) {
        return;
    }
    QDialog::accept();
}

}  // namespace st::ui
