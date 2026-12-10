#include "ui/DialogRules.h"

#include <QAbstractItemView>
#include <QAbstractButton>
#include <QApplication>
#include <QDialog>
#include <QEvent>
#include <QFormLayout>
#include <QLabel>
#include <QLayout>
#include <QPlainTextEdit>
#include <QScreen>
#include <algorithm>
#include <QTextEdit>

namespace st::ui {

namespace {

QString labelText(const QLabel* label) {
    QString t = label->text();
    t.remove(QLatin1Char('&'));
    t = t.trimmed();
    if (t.endsWith(QLatin1Char(':'))) t.chop(1);
    return t;
}

void collectFocusable(QLayoutItem* item, QList<QWidget*>& out) {
    if (item == nullptr) return;
    if (QWidget* w = item->widget()) {
        if ((w->focusPolicy() & Qt::TabFocus) == Qt::TabFocus) out << w;
        for (QWidget* c : w->findChildren<QWidget*>()) {
            if ((c->focusPolicy() & Qt::TabFocus) == Qt::TabFocus && c->focusProxy() == nullptr) out << c;
        }
        return;
    }
    if (QLayout* l = item->layout()) {
        for (int i = 0; i < l->count(); ++i) collectFocusable(l->itemAt(i), out);
    }
}

}  // namespace

void nameFormFields(QWidget* root) {
    if (root == nullptr) return;
    for (auto* form : root->findChildren<QFormLayout*>()) {
        for (int row = 0; row < form->rowCount(); ++row) {
            auto* label = qobject_cast<QLabel*>(form->itemAt(row, QFormLayout::LabelRole) ? form->itemAt(row, QFormLayout::LabelRole)->widget() : nullptr);
            if (label == nullptr || labelText(label).isEmpty()) continue;
            QList<QWidget*> fields;
            collectFocusable(form->itemAt(row, QFormLayout::FieldRole), fields);
            for (QWidget* w : fields) {
                if (!w->accessibleName().isEmpty() || qobject_cast<QAbstractButton*>(w) != nullptr) continue;  // buttons name themselves
                if (label->buddy() == w) continue;  // Qt names it from the label already
                w->setAccessibleName(labelText(label));
            }
        }
    }
}

QSize fittedSize(QSize size, QSize minimum, QSize available, QSize frame) {
    const QSize room = available - frame;
    return QSize(std::max(std::min(size.width(), room.width()), minimum.width()), std::max(std::min(size.height(), room.height()), minimum.height()));
}

void fitToScreen(QWidget* window) {
    if (window == nullptr || window->screen() == nullptr) return;
    const QRect area = window->screen()->availableGeometry();
    const QSize frame(16, 39);  // borders and title bar; the frame is not known before the first show
    const QSize fitted = fittedSize(window->size(), window->minimumSizeHint().expandedTo(window->minimumSize()), area.size(), frame);
    if (fitted != window->size()) window->resize(fitted);
    // Keep the whole window, title bar included, on the screen area.
    QPoint pos = window->pos();
    pos.setX(std::clamp(pos.x(), area.left(), std::max(area.left(), area.right() - fitted.width() - frame.width())));
    pos.setY(std::clamp(pos.y(), area.top(), std::max(area.top(), area.bottom() - fitted.height() - frame.height())));
    if (pos != window->pos()) window->move(pos);
}

void applyDialogKeyboardRules(QWidget* root) {
    if (root == nullptr) return;
    nameFormFields(root);
    for (auto* e : root->findChildren<QPlainTextEdit*>()) e->setTabChangesFocus(true);
    for (auto* e : root->findChildren<QTextEdit*>()) e->setTabChangesFocus(true);
    for (auto* v : root->findChildren<QAbstractItemView*>()) v->setTabKeyNavigation(false);
}

namespace {

class DialogKeyboardFilter : public QObject {
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->type() == QEvent::Show) {
            if (auto* dialog = qobject_cast<QDialog*>(watched)) {
                applyDialogKeyboardRules(dialog);
                fitToScreen(dialog);
            }
        }
        return false;
    }
};

}  // namespace

void installDialogKeyboardRules() {
    static DialogKeyboardFilter* filter = nullptr;
    if (filter != nullptr || qApp == nullptr) return;
    filter = new DialogKeyboardFilter(qApp);
    qApp->installEventFilter(filter);
}

}  // namespace st::ui
