#include "ui/UnsavedEdits.h"

#include <QAbstractButton>
#include <QCoreApplication>
#include <QDir>
#include <QFileDialog>
#include <QMessageBox>
#include <QPointer>
#include <QPushButton>
#include <memory>

namespace st::ui {

namespace {
QString tr(const char* text) { return QCoreApplication::translate("st::ui::UnsavedEdits", text); }
}  // namespace

QString describeUnsavedEdits(const QList<UnsavedEdit>& files) {
    QStringList lines;
    for (const UnsavedEdit& f : files) {
        QString where = f.remotePath.isEmpty() ? f.name : f.remotePath;
        if (!f.server.isEmpty()) where = f.server + QStringLiteral(": ") + where;
        if (!f.baseKnown) where += tr(" (not known whether it was uploaded)");
        lines << where;
    }
    return lines.join(QLatin1Char('\n'));
}

QMessageBox* askAboutUnsavedEdits(QWidget* parent, const QList<UnsavedEdit>& files, const QString& problem, UnsavedEditsAnswerFn answer) {
    QString text = tr("Edited files have changes that were not uploaded to the server:");
    if (!problem.isEmpty()) text = problem + QStringLiteral("\n\n") + text;
    auto* box = new QMessageBox(QMessageBox::Warning, tr("Edited Files Not Uploaded"),
                                text + QStringLiteral("\n\n") + describeUnsavedEdits(files) +
                                    tr("\n\nUpload them now, save copies in a folder you choose, or discard the changes."),
                                QMessageBox::NoButton, parent);
    box->setAttribute(Qt::WA_DeleteOnClose);
    QAbstractButton* upload = box->addButton(tr("&Upload Now"), QMessageBox::AcceptRole);
    QAbstractButton* save = box->addButton(tr("&Save Copies..."), QMessageBox::ActionRole);
    QAbstractButton* discard = box->addButton(tr("&Discard Changes"), QMessageBox::DestructiveRole);
    QAbstractButton* cancel = box->addButton(QMessageBox::Cancel);
    box->setDefaultButton(qobject_cast<QPushButton*>(upload));
    box->setEscapeButton(cancel);
    // Exactly one answer, also when the box goes without a click (Esc, its parent destroyed).
    auto once = std::make_shared<UnsavedEditsAnswerFn>(std::move(answer));
    QObject::connect(box, &QMessageBox::finished, box, [box, once, upload, save, discard] {
        if (!*once) return;
        const auto fn = std::exchange(*once, nullptr);
        QAbstractButton* clicked = box->clickedButton();
        UnsavedEditsAnswer a;
        if (clicked == upload) {
            a.choice = UnsavedEditsChoice::Upload;
        } else if (clicked == discard) {
            a.choice = UnsavedEditsChoice::Discard;
        } else if (clicked == save) {
            QPointer<QWidget> owner = box->parentWidget();
            a.folder = QFileDialog::getExistingDirectory(owner, tr("Save Copies of the Edited Files In"));
            a.choice = a.folder.isEmpty() ? UnsavedEditsChoice::Cancel : UnsavedEditsChoice::SaveCopies;
        }
        fn(a);
    });
    QObject::connect(box, &QObject::destroyed, [once] {
        if (*once) std::exchange(*once, nullptr)(UnsavedEditsAnswer{});
    });
    box->open();
    return box;
}

QMessageBox* offerRecoveredEdits(QWidget* parent, const QList<UnsavedEdit>& files) {
    if (files.isEmpty()) return nullptr;
    auto* box = new QMessageBox(QMessageBox::Warning, tr("Edited Files Not Uploaded"),
                                tr("When SecureTerminal ended the last time, these edited remote files had changes that were "
                                   "not uploaded:\n\n%1\n\nSave copies in a folder you choose (then open the SFTP browser and "
                                   "upload them), discard them, or decide later (they are offered again at the next start).")
                                    .arg(describeUnsavedEdits(files)),
                                QMessageBox::NoButton, parent);
    box->setAttribute(Qt::WA_DeleteOnClose);
    QAbstractButton* save = box->addButton(tr("&Save Copies..."), QMessageBox::AcceptRole);
    QAbstractButton* discard = box->addButton(tr("&Discard"), QMessageBox::DestructiveRole);
    QAbstractButton* later = box->addButton(tr("Decide &Later"), QMessageBox::RejectRole);
    box->setDefaultButton(qobject_cast<QPushButton*>(save));
    box->setEscapeButton(later);
    QObject::connect(box, &QMessageBox::finished, box, [box, files, save, discard] {
        QAbstractButton* clicked = box->clickedButton();
        QPointer<QWidget> owner = box->parentWidget();
        if (clicked == discard) {
            const auto sure = QMessageBox::question(owner, tr("Discard Edited Files"),
                                                    tr("Delete the changes to these files? This cannot be undone.\n\n%1").arg(describeUnsavedEdits(files)),
                                                    QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Cancel);
            if (sure == QMessageBox::Discard) RemoteEditManager::discardRecovered(files);
        } else if (clicked == save) {
            const QString folder = QFileDialog::getExistingDirectory(owner, tr("Save Copies of the Edited Files In"));
            if (folder.isEmpty()) return;
            const QStringList failed = RemoteEditManager::saveRecoveredCopies(files, folder);
            if (!failed.isEmpty()) {
                QMessageBox::warning(owner, tr("Edited Files Not Uploaded"),
                                     tr("These files could not be saved in %1 and are offered again at the next start:\n\n%2")
                                         .arg(QDir::toNativeSeparators(folder), failed.join(QLatin1Char('\n'))));
            }
        }
    });
    box->open();
    return box;
}

}  // namespace st::ui
