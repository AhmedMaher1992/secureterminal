#include "ui/AppStyle.h"

#include <QAction>
#include <QApplication>
#include <QIconEngine>
#include <QPainter>
#include <QPalette>
#include <QPixmap>
#include <QProxyStyle>
#include <QStyleFactory>
#include <QStyleOption>
#include <QToolButton>

namespace st::ui {

void drawThemeMark(QPainter& painter, const QRectF& rect, ThemeMark mark) {
    // A 10x10 grid inside the rectangle; lines are one device-independent pixel (a little more when scaled up).
    const qreal side = qMin(rect.width(), rect.height());
    const qreal unit = side / 10.0;
    const QPointF origin = rect.center() - QPointF(side / 2, side / 2);
    const auto at = [&](qreal x, qreal y) { return origin + QPointF(x * unit, y * unit); };
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    QPen pen = painter.pen();
    pen.setWidthF(qMax(1.2, unit * 1.1));
    pen.setCapStyle(Qt::RoundCap);
    pen.setJoinStyle(Qt::MiterJoin);
    painter.setPen(pen);
    painter.setBrush(Qt::NoBrush);
    switch (mark) {
        case ThemeMark::Close:
            painter.drawLine(at(1.5, 1.5), at(8.5, 8.5));
            painter.drawLine(at(8.5, 1.5), at(1.5, 8.5));
            break;
        case ThemeMark::Float:
            painter.drawRect(QRectF(at(1, 3.2), at(6.8, 9)));
            painter.drawPolyline(QPolygonF({at(3.2, 1), at(9, 1), at(9, 6.8)}));
            break;
        case ThemeMark::ArrowDown: painter.drawPolyline(QPolygonF({at(1.5, 3.2), at(5, 6.8), at(8.5, 3.2)})); break;
        case ThemeMark::ArrowUp: painter.drawPolyline(QPolygonF({at(1.5, 6.8), at(5, 3.2), at(8.5, 6.8)})); break;
        case ThemeMark::ArrowLeft: painter.drawPolyline(QPolygonF({at(6.8, 1.5), at(3.2, 5), at(6.8, 8.5)})); break;
        case ThemeMark::ArrowRight: painter.drawPolyline(QPolygonF({at(3.2, 1.5), at(6.8, 5), at(3.2, 8.5)})); break;
    }
    painter.restore();
}

namespace {

class ThemeIconEngine final : public QIconEngine {
public:
    explicit ThemeIconEngine(ThemeMark mark) : m_mark(mark) {}

    void paint(QPainter* painter, const QRect& rect, QIcon::Mode mode, QIcon::State) override {
        const QPalette palette = QApplication::palette();
        painter->save();
        painter->setPen(palette.color(mode == QIcon::Disabled ? QPalette::Disabled : QPalette::Active, QPalette::WindowText));
        const qreal margin = qMin(rect.width(), rect.height()) * 0.15;
        drawThemeMark(*painter, QRectF(rect).adjusted(margin, margin, -margin, -margin), m_mark);
        painter->restore();
    }
    QPixmap pixmap(const QSize& size, QIcon::Mode mode, QIcon::State state) override {
        QPixmap pm(size);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        paint(&p, QRect(QPoint(0, 0), size), mode, state);
        return pm;
    }
    QIconEngine* clone() const override { return new ThemeIconEngine(m_mark); }
    QString key() const override { return QStringLiteral("st-theme-mark"); }

private:
    ThemeMark m_mark;
};

class AppStyle final : public QProxyStyle {
public:
    using QProxyStyle::QProxyStyle;

    using QProxyStyle::polish;
    void polish(QWidget* widget) override {
        QProxyStyle::polish(widget);
        // Qt gives the button that clears a text field no name; a screen reader would only say "button" (Phase 15, found by
        // the UI Automation walk of a field with text in it).
        if (widget->inherits("QLineEditIconButton") && widget->accessibleName().isEmpty()) {
            const auto* button = qobject_cast<const QToolButton*>(widget);
            const QAction* action = button != nullptr ? button->defaultAction() : nullptr;
            if (action != nullptr && action->objectName() == QLatin1String("_q_qlineeditclearaction")) widget->setAccessibleName(tr("Clear"));
        }
    }

    QIcon standardIcon(StandardPixmap which, const QStyleOption* option, const QWidget* widget) const override {
        // QDockWidget asks for the buttons of a title bar: "close", and "normal" as its float icon.
        if (widget != nullptr && widget->inherits("QDockWidget")) {
            if (which == SP_TitleBarCloseButton || which == SP_DockWidgetCloseButton) return themeIcon(ThemeMark::Close);
            if (which == SP_TitleBarNormalButton) return themeIcon(ThemeMark::Float);
        }
        return QProxyStyle::standardIcon(which, option, widget);
    }

    // The menu part of a tool button: the Windows styles paint its arrow from a bitmap that is dark in both schemes.
    void drawComplexControl(ComplexControl control, const QStyleOptionComplex* option, QPainter* painter, const QWidget* widget) const override {
        const auto* tool = control == CC_ToolButton ? qstyleoption_cast<const QStyleOptionToolButton*>(option) : nullptr;
        if (tool == nullptr || (tool->features & QStyleOptionToolButton::MenuButtonPopup) == 0 || (tool->subControls & SC_ToolButtonMenu) == 0) {
            QProxyStyle::drawComplexControl(control, option, painter, widget);
            return;
        }
        QStyleOptionToolButton button(*tool);
        button.subControls &= ~SC_ToolButtonMenu;
        button.features &= ~QStyleOptionToolButton::HasMenu;  // else the base draws a second, small arrow in the corner
        QProxyStyle::drawComplexControl(control, &button, painter, widget);
        QStyleOption arrow(*tool);
        arrow.rect = proxy()->subControlRect(CC_ToolButton, tool, SC_ToolButtonMenu, widget);
        drawPrimitive(PE_IndicatorArrowDown, &arrow, painter, widget);
    }

    void drawPrimitive(PrimitiveElement element, const QStyleOption* option, QPainter* painter, const QWidget* widget) const override {
        if (element == PE_IndicatorArrowDown && option != nullptr && qobject_cast<const QToolButton*>(widget) != nullptr) {
            painter->save();
            painter->setPen(option->palette.color((option->state & State_Enabled) != 0 ? QPalette::Active : QPalette::Disabled, QPalette::ButtonText));
            const qreal side = qMin<qreal>(8.0, qMin(option->rect.width(), option->rect.height()));
            QRectF box(0, 0, side, side);
            box.moveCenter(QRectF(option->rect).center());
            drawThemeMark(*painter, box, ThemeMark::ArrowDown);
            painter->restore();
            return;
        }
        QProxyStyle::drawPrimitive(element, option, painter, widget);
    }
};

}  // namespace

QIcon themeIcon(ThemeMark mark) { return QIcon(new ThemeIconEngine(mark)); }

void installAppStyle() {
    static bool installed = false;
    if (installed) return;
    installed = true;
    QStyle* base = QStyleFactory::create(QApplication::style()->name());
    if (base == nullptr) return;  // an unknown platform style: leave it alone
    QApplication::setStyle(new AppStyle(base));
}

}  // namespace st::ui
