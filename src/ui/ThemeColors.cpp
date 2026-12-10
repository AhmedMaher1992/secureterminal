#include "ui/ThemeColors.h"

#include <QApplication>
#include <QPalette>
#include <QStyleHints>
#include <QWidget>

namespace st::ui {

bool darkScheme() {
    const Qt::ColorScheme scheme = QGuiApplication::styleHints()->colorScheme();
    if (scheme == Qt::ColorScheme::Dark) return true;
    if (scheme == Qt::ColorScheme::Light) return false;
    return QApplication::palette().color(QPalette::Window).lightness() < 128;
}

namespace {

QString colourFor(TextTone tone) {
    const bool dark = darkScheme();
    switch (tone) {
        case TextTone::Error: return dark ? QStringLiteral("#ff8a80") : QStringLiteral("#b00020");
        case TextTone::Caution: return dark ? QStringLiteral("#ffab91") : QStringLiteral("#a1260d");
        case TextTone::Notice: return dark ? QStringLiteral("#ffcc80") : QStringLiteral("#8a5300");
    }
    return {};
}

void apply(QWidget* widget, TextTone tone) { widget->setStyleSheet(QStringLiteral("color: %1;").arg(colourFor(tone))); }

}  // namespace

void setTextTone(QWidget* widget, TextTone tone) {
    if (widget == nullptr) return;
    apply(widget, tone);
    QObject::connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, widget, [widget, tone] { apply(widget, tone); });
}

}  // namespace st::ui
