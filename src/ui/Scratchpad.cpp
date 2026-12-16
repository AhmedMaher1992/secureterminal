#include "ui/Scratchpad.h"

#include <QAction>
#include <QCheckBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextDocumentLayout>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollBar>
#include <QStringDecoder>
#include <QTextBlock>
#include <QTextDocument>
#include <QVBoxLayout>

#include "ui/ThemeColors.h"

namespace st::ui {

namespace {
const QByteArray kBom("\xef\xbb\xbf");
}

// ----------------------------------------------------------------------------------------------------- text

std::optional<ScratchpadText> decodeScratchpad(const QByteArray& bytes, QString* why) {
    const auto fail = [why](const QString& reason) -> std::optional<ScratchpadText> {
        if (why != nullptr) *why = reason;
        return std::nullopt;
    };
    if (bytes.size() > kMaxScratchpadBytes) return fail(Scratchpad::tr("The file is larger than 5 MB."));
    if (bytes.contains('\0')) return fail(Scratchpad::tr("This is not a text file."));
    ScratchpadText out;
    out.bom = bytes.startsWith(kBom);
    QStringDecoder decoder(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless | QStringDecoder::Flag::ConvertInitialBom);
    out.text = decoder.decode(out.bom ? bytes.mid(kBom.size()) : bytes);
    if (decoder.hasError()) return fail(Scratchpad::tr("The file is not UTF-8 text."));
    // Windows line ends are kept when all of them are; a mixture is saved with the kind that is more frequent.
    const qsizetype crlf = out.text.count(QLatin1String("\r\n"));
    out.crlf = crlf > 0 && crlf * 2 >= out.text.count(QLatin1Char('\n'));
    out.text.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    return out;
}

QByteArray encodeScratchpad(const ScratchpadText& text) {
    QString out = text.text;
    if (text.crlf) out.replace(QLatin1Char('\n'), QLatin1String("\r\n"));
    return (text.bom ? kBom : QByteArray()) + out.toUtf8();
}

// --------------------------------------------------------------------------------------------------- widget

Scratchpad::Scratchpad(QWidget* parent) : QWidget(parent) {
    m_editor = new QPlainTextEdit(this);
    m_editor->setObjectName(QStringLiteral("scratchpad"));
    m_editor->setAccessibleName(tr("Scratchpad"));
    m_editor->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_editor->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_editor->setTabChangesFocus(false);
    m_editor->setFrameShape(QFrame::NoFrame);
    // Documents of our own: the one an editor starts with is deleted when another takes its place.
    const auto document = [this] {
        auto* d = new QTextDocument(this);
        d->setDocumentLayout(new QPlainTextDocumentLayout(d));
        d->setDefaultFont(m_editor->font());
        return d;
    };
    m_text = document();
    m_curtain = document();
    m_editor->setDocument(m_text);
    setFocusProxy(m_editor);

    m_findBar = new QWidget(this);
    auto* bar = new QHBoxLayout(m_findBar);
    bar->setContentsMargins(6, 3, 6, 3);
    m_find = new QLineEdit(m_findBar);
    m_find->setAccessibleName(tr("Find in the scratchpad"));
    m_find->setPlaceholderText(tr("Find"));
    m_findCase = new QCheckBox(tr("Match case"), m_findBar);
    auto* previous = new QPushButton(tr("Previous"), m_findBar);
    auto* next = new QPushButton(tr("Next"), m_findBar);
    auto* close = new QPushButton(tr("Close"), m_findBar);
    m_findStatus = new QLabel(m_findBar);
    setTextTone(m_findStatus, TextTone::Caution);
    bar->addWidget(m_find, 1);
    bar->addWidget(m_findCase);
    bar->addWidget(previous);
    bar->addWidget(next);
    bar->addWidget(m_findStatus);
    bar->addWidget(close);
    m_findBar->hide();
    connect(next, &QPushButton::clicked, this, [this] { findNext(true); });
    connect(previous, &QPushButton::clicked, this, [this] { findNext(false); });
    connect(close, &QPushButton::clicked, this, &Scratchpad::closeFind);
    connect(m_find, &QLineEdit::textChanged, this, [this] { m_findStatus->clear(); });

    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(m_editor, 1);
    layout->addWidget(m_findBar);

    const auto command = [this](const QKeySequence& key, const std::function<void()>& run) {
        auto* a = new QAction(this);
        a->setShortcut(key);
        a->setShortcutContext(Qt::WidgetWithChildrenShortcut);
        connect(a, &QAction::triggered, this, run);
        addAction(a);
    };
    command(QKeySequence(Qt::CTRL | Qt::Key_S), [this] { save(); });
    m_editor->installEventFilter(this);
    m_find->installEventFilter(this);
    connect(m_text, &QTextDocument::modificationChanged, this, &Scratchpad::titleChanged);

    askUnsaved = [this] {
        QMessageBox box(QMessageBox::Warning, tr("Scratchpad"), tr("\"%1\" has changes that were not saved.").arg(m_path.isEmpty() ? tr("Scratchpad") : QFileInfo(m_path).fileName()),
                        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, this);
        box.setDefaultButton(QMessageBox::Save);
        const int answer = box.exec();
        return answer == QMessageBox::Save ? Answer::Save : answer == QMessageBox::Discard ? Answer::Discard : Answer::Cancel;
    };
    askPath = [this](const QString& suggested) {
        return QFileDialog::getSaveFileName(this, tr("Save Scratchpad"), suggested, tr("Text files (*.txt *.md);;All files (*)"));
    };
    askOverwriteChanged = [this] {
        return QMessageBox::question(this, tr("Scratchpad"), tr("Another program changed the file since it was opened here. Replace it with your text?"),
                                     QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes;
    };
    tell = [this](const QString& problem) { QMessageBox::warning(this, tr("Scratchpad"), problem); };
}

bool Scratchpad::isModified() const { return m_text->isModified(); }

ScratchpadText Scratchpad::unsavedText() const { return {m_text->toPlainText(), m_bom, m_crlf}; }

void Scratchpad::restore(const QString& path, const ScratchpadText& text) {
    m_editor->setPlainText(text.text);
    m_bom = text.bom;
    m_crlf = text.crlf;
    m_path = path;
    // The file may have been changed or removed since. Not known here, so saving over an existing one asks.
    m_fileTime = {};
    m_text->setModified(true);
    emit titleChanged();
}

QString Scratchpad::title() const {
    return (m_path.isEmpty() ? tr("Scratchpad") : QFileInfo(m_path).fileName()) + (isModified() ? QStringLiteral(" *") : QString());
}

bool Scratchpad::openFile(const QString& path, QString* why) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (why != nullptr) *why = tr("The file cannot be opened: %1").arg(f.errorString());
        return false;
    }
    if (f.size() > kMaxScratchpadBytes) {
        if (why != nullptr) *why = tr("The file is larger than 5 MB.");
        return false;
    }
    const auto text = decodeScratchpad(f.readAll(), why);
    if (!text) return false;
    m_editor->setPlainText(text->text);
    m_bom = text->bom;
    m_crlf = text->crlf;
    m_path = path;
    m_fileTime = QFileInfo(path).lastModified();
    m_editor->document()->setModified(false);
    emit titleChanged();
    return true;
}

bool Scratchpad::writeTo(const QString& path) {
    QSaveFile out(path);  // the old file stays until the new one is complete
    const QByteArray bytes = encodeScratchpad({m_editor->toPlainText(), m_bom, m_crlf});
    if (!out.open(QIODevice::WriteOnly) || out.write(bytes) != bytes.size() || !out.commit()) {
        tell(tr("The file could not be saved: %1").arg(out.errorString()));
        return false;
    }
    m_path = path;
    m_fileTime = QFileInfo(path).lastModified();
    m_editor->document()->setModified(false);
    emit titleChanged();
    return true;
}

bool Scratchpad::save() {
    if (m_hidden || m_editor->isReadOnly()) return false;  // locked
    if (m_path.isEmpty()) return saveAs();
    const QFileInfo now(m_path);
    if (now.exists() && now.lastModified() != m_fileTime && !askOverwriteChanged()) return false;
    return writeTo(m_path);
}

bool Scratchpad::saveAs() {
    if (m_hidden || m_editor->isReadOnly()) return false;
    const QString path = askPath(m_path.isEmpty() ? QStringLiteral("notes.txt") : m_path);
    return !path.isEmpty() && writeTo(path);
}

bool Scratchpad::confirmClose() {
    if (!isModified()) return true;
    switch (askUnsaved()) {
        case Answer::Save: return save();
        case Answer::Discard: return true;
        case Answer::Cancel: break;
    }
    return false;
}

// ----------------------------------------------------------------------------------------------------- find

bool Scratchpad::isFindOpen() const { return m_findBar->isVisibleTo(this); }

void Scratchpad::openFind() {
    if (m_hidden) return;
    m_findBar->show();
    if (const QString chosen = m_editor->textCursor().selectedText(); !chosen.isEmpty() && !chosen.contains(QChar::ParagraphSeparator)) m_find->setText(chosen);
    m_find->setFocus(Qt::ShortcutFocusReason);
    m_find->selectAll();
}

void Scratchpad::closeFind() {
    m_findBar->hide();
    m_findStatus->clear();
    m_editor->setFocus();
}

bool Scratchpad::findNext(bool forward) {
    const QString what = m_find->text();
    if (what.isEmpty() || m_hidden) return false;
    QTextDocument::FindFlags flags;
    if (!forward) flags |= QTextDocument::FindBackward;
    if (m_findCase->isChecked()) flags |= QTextDocument::FindCaseSensitively;
    if (m_editor->find(what, flags)) {
        m_findStatus->clear();
        return true;
    }
    // From the other end.
    const QTextCursor before = m_editor->textCursor();
    QTextCursor cursor = before;
    cursor.movePosition(forward ? QTextCursor::Start : QTextCursor::End);
    m_editor->setTextCursor(cursor);
    if (m_editor->find(what, flags)) {
        m_findStatus->setText(forward ? tr("From the top") : tr("From the end"));
        return true;
    }
    m_editor->setTextCursor(before);
    m_findStatus->setText(tr("Not found"));
    return false;
}

bool Scratchpad::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_editor && event->type() == QEvent::FocusIn) emit focused();
    if (event->type() == QEvent::KeyPress) {
        const auto* key = static_cast<QKeyEvent*>(event);
        if (key->key() == Qt::Key_Escape && isFindOpen()) {
            closeFind();
            return true;
        }
        if (watched == m_find && (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter)) {
            findNext((key->modifiers() & Qt::ShiftModifier) == 0);
            return true;
        }
        if (key->key() == Qt::Key_F3 && isFindOpen()) {
            findNext((key->modifiers() & Qt::ShiftModifier) == 0);
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

// ----------------------------------------------------------------------------------------------------- lock

void Scratchpad::setLocked(bool locked, bool hidden) {
    hidden = hidden && locked;
    if (locked) m_findBar->hide();
    if (hidden != m_hidden) {
        // Taken out rather than covered: a hidden editor still answers UI Automation. The document stays as it is, with its
        // undo history; the cursor and the scroll position belong to the editor and are put back.
        if (hidden) {
            const QTextCursor cursor = m_editor->textCursor();
            m_place = {cursor.anchor(), cursor.position(), m_editor->verticalScrollBar()->value(), m_editor->horizontalScrollBar()->value()};
            m_hidden = true;
            m_editor->setDocument(m_curtain);
        } else {
            m_hidden = false;
            m_text->setDefaultFont(m_editor->font());
            m_editor->setDocument(m_text);
            QTextCursor cursor(m_text);
            cursor.setPosition(m_place.anchor);
            cursor.setPosition(m_place.position, QTextCursor::KeepAnchor);
            m_editor->setTextCursor(cursor);
            m_editor->verticalScrollBar()->setValue(m_place.top);
            m_editor->horizontalScrollBar()->setValue(m_place.left);
        }
    }
    m_editor->setReadOnly(locked);
    m_editor->setContextMenuPolicy(locked ? Qt::NoContextMenu : Qt::DefaultContextMenu);
}

}  // namespace st::ui
