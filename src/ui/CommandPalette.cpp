#include "ui/CommandPalette.h"

#include <QAction>
#include <QKeyEvent>
#include <QLineEdit>
#include <QListWidget>
#include <QVBoxLayout>
#include <algorithm>

namespace st::ui {

namespace {
QString plainText(const QAction* a) {
    QString t = a->text().section(QLatin1Char('\t'), 0, 0);  // Terminal-category actions carry "\t<key>"
    t.remove(QLatin1Char('&'));
    return t;
}
}  // namespace

CommandPalette::CommandPalette(const QList<QAction*>& actions, QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("Command Palette"));
    setModal(true);
    auto* layout = new QVBoxLayout(this);
    m_query = new QLineEdit(this);
    m_query->setPlaceholderText(tr("Search commands"));
    m_list = new QListWidget(this);
    m_query->setAccessibleName(tr("Search commands"));  // Phase 12: no label names it
    m_list->setAccessibleName(tr("Commands"));  // Phase 12: no label names it
    layout->addWidget(m_query);
    layout->addWidget(m_list);

    QList<QAction*> enabled;
    for (QAction* a : actions) {
        if (a != nullptr && a->isEnabled() && !plainText(a).isEmpty()) enabled.push_back(a);
    }
    std::sort(enabled.begin(), enabled.end(), [](const QAction* a, const QAction* b) {
        return QString::localeAwareCompare(plainText(a), plainText(b)) < 0;
    });
    for (QAction* a : enabled) {
        auto* item = new QListWidgetItem(plainText(a), m_list);
        const QKeySequence key = a->shortcut();
        if (!key.isEmpty()) item->setToolTip(key.toString(QKeySequence::NativeText));
        item->setData(Qt::UserRole, static_cast<int>(m_actions.size()));
        m_actions.push_back(a);
    }

    connect(m_query, &QLineEdit::textChanged, this, &CommandPalette::filter);
    connect(m_query, &QLineEdit::returnPressed, this, [this] { invokeCurrent(); });
    connect(m_list, &QListWidget::itemActivated, this, [this](QListWidgetItem*) { invokeCurrent(); });
    // Up/Down in the query field move through the list, so the mouse is never needed.
    m_query->installEventFilter(this);
    filter();
    resize(520, 420);
    m_query->setFocus();
}

void CommandPalette::setQuery(const QString& text) { m_query->setText(text); }

void CommandPalette::filter() {
    const QStringList words = m_query->text().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    int first = -1;
    for (int i = 0; i < m_list->count(); ++i) {
        QListWidgetItem* item = m_list->item(i);
        bool match = true;
        for (const QString& w : words) {  // every word must appear, in any order ("tab close" finds "Close Tab")
            if (!item->text().contains(w, Qt::CaseInsensitive)) {
                match = false;
                break;
            }
        }
        item->setHidden(!match);
        if (match && first < 0) first = i;
    }
    m_list->setCurrentRow(first);
}

QStringList CommandPalette::visibleCommands() const {
    QStringList out;
    for (int i = 0; i < m_list->count(); ++i) {
        if (!m_list->item(i)->isHidden()) out << m_list->item(i)->text();
    }
    return out;
}

QString CommandPalette::currentCommand() const {
    const QListWidgetItem* item = m_list->currentItem();
    return item != nullptr && !item->isHidden() ? item->text() : QString();
}

bool CommandPalette::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_query && event->type() == QEvent::KeyPress) {
        const int key = static_cast<QKeyEvent*>(event)->key();
        if (key == Qt::Key_Down || key == Qt::Key_Up) {
            const int step = key == Qt::Key_Down ? 1 : -1;
            for (int i = m_list->currentRow() + step; i >= 0 && i < m_list->count(); i += step) {
                if (!m_list->item(i)->isHidden()) {
                    m_list->setCurrentRow(i);
                    break;
                }
            }
            return true;
        }
    }
    return QDialog::eventFilter(watched, event);
}

bool CommandPalette::invokeCurrent() {
    const QListWidgetItem* item = m_list->currentItem();
    if (item == nullptr || item->isHidden()) return false;
    const QPointer<QAction> action = m_actions.value(item->data(Qt::UserRole).toInt());
    accept();  // close first: the action may open its own dialog or move focus
    if (action.isNull() || !action->isEnabled()) return false;  // state may have changed while the palette was open
    action->trigger();
    return true;
}

}  // namespace st::ui
