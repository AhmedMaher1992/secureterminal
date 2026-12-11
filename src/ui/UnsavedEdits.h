#pragma once

#include <QList>
#include <QString>
#include <functional>

#include "ui/RemoteEditor.h"

class QWidget;
class QMessageBox;

namespace st::ui {

/// Phase 13: what the user chose for edited remote files that were not uploaded when an SFTP browser (or the
/// application) closes.
enum class UnsavedEditsChoice { Upload, SaveCopies, Discard, Cancel };
struct UnsavedEditsAnswer {
    UnsavedEditsChoice choice = UnsavedEditsChoice::Cancel;
    QString folder;  // SaveCopies: where the copies go
};
using UnsavedEditsAnswerFn = std::function<void(const UnsavedEditsAnswer&)>;

/// The text listing the files ("server: /remote/path"), one per line.
[[nodiscard]] QString describeUnsavedEdits(const QList<UnsavedEdit>& files);

/// The question asked before closing: Upload Now / Save Copies... / Discard Changes / Cancel. Not modal for the
/// application and nothing blocks: `answer` is called once, later (Esc or closing the box is Cancel). `problem` says why
/// it is asked again (an upload failed, a copy could not be saved). Returns the box (deleted when it closes).
QMessageBox* askAboutUnsavedEdits(QWidget* parent, const QList<UnsavedEdit>& files, const QString& problem, UnsavedEditsAnswerFn answer);

/// At start: edited files that a previous run did not upload (it crashed, was killed or was closed without asking).
/// Offers Save Copies... / Discard / Decide Later in a box that is not modal for the application. Returns the box, or
/// nullptr when there is nothing to offer.
QMessageBox* offerRecoveredEdits(QWidget* parent, const QList<UnsavedEdit>& files);

}  // namespace st::ui
