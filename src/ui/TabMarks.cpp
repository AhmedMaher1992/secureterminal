#include "ui/TabMarks.h"

#include <QApplication>
#include <QCoreApplication>
#include <QIconEngine>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPixmap>

#include "ui/ThemeColors.h"

namespace st::ui {

using st::sessions::TabColor;
using st::workspace::PaneStatus;

namespace {

QString tr(const char* text) { return QCoreApplication::translate("TabMarks", text); }

// The colour only supports the shape. Both sets have at least 3:1 against the tab background of their theme.
QColor stateColour(PaneStatus s) {
    const bool dark = darkScheme();
    switch (s) {
        case PaneStatus::Running:
        case PaneStatus::Connected: return dark ? QColor(0x4c, 0xc3, 0x62) : QColor(0x1a, 0x7f, 0x37);
        case PaneStatus::Connecting:
        case PaneStatus::Authenticating:
        case PaneStatus::HostKeyVerification:
        case PaneStatus::Disconnecting: return dark ? QColor(0xf0, 0xb4, 0x29) : QColor(0x9a, 0x67, 0x00);
        case PaneStatus::Failed: return dark ? QColor(0xff, 0x7b, 0x72) : QColor(0xc4, 0x1e, 0x2a);
        case PaneStatus::Disconnected:
        case PaneStatus::Queued:
        case PaneStatus::Idle: return dark ? QColor(0xa8, 0xa8, 0xa8) : QColor(0x66, 0x66, 0x66);
    }
    return Qt::gray;
}

class MarksIconEngine final : public QIconEngine {
public:
    MarksIconEngine(PaneStatus status, PaneMarks marks) : m_status(status), m_marks(marks) {}

    void paint(QPainter* painter, const QRect& rect, QIcon::Mode, QIcon::State) override {
        const qreal side = rect.height();
        QRectF box(rect.left(), rect.top(), side, side);
        painter->save();
        painter->setPen(QApplication::palette().color(QPalette::WindowText));
        if (m_marks.document) drawMark(*painter, box, Mark::Document);
        else drawState(*painter, box, m_status);
        const auto next = [&](bool show, Mark mark) {
            if (!show) return;
            box.translate(side, 0);
            drawMark(*painter, box, mark);
        };
        next(m_marks.newOutput, Mark::NewOutput);
        next(m_marks.idleMinutes > 0, Mark::Idle);
        next(m_marks.locked, Mark::Locked);
        painter->restore();
    }
    QSize actualSize(const QSize& size, QIcon::Mode, QIcon::State) override {
        const int side = std::min(size.height(), size.width());
        return {std::min(size.width(), side * markSlots(m_marks)), side};
    }
    QPixmap pixmap(const QSize& size, QIcon::Mode mode, QIcon::State state) override {
        QPixmap pm(size);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        paint(&p, QRect(QPoint(0, 0), size), mode, state);
        return pm;
    }
    QIconEngine* clone() const override { return new MarksIconEngine(m_status, m_marks); }
    QString key() const override { return QStringLiteral("st-tab-marks"); }

private:
    PaneStatus m_status;
    PaneMarks m_marks;
};

}  // namespace

void drawState(QPainter& painter, const QRectF& rect, PaneStatus status) {
    const qreal unit = std::min(rect.width(), rect.height()) / 16.0;
    const QRectF disc(rect.center() - QPointF(4.5 * unit, 4.5 * unit), QSizeF(9 * unit, 9 * unit));
    const QColor colour = stateColour(status);
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(colour, 1.6 * unit));
    painter.setBrush(Qt::NoBrush);
    switch (status) {
        case PaneStatus::Running:
        case PaneStatus::Connected:
            painter.setBrush(colour);
            painter.drawEllipse(disc);
            break;
        case PaneStatus::Connecting:
        case PaneStatus::Authenticating:
        case PaneStatus::HostKeyVerification:
        case PaneStatus::Disconnecting:
            painter.drawEllipse(disc);
            painter.setBrush(colour);
            painter.setPen(Qt::NoPen);
            painter.drawChord(disc, 90 * 16, 180 * 16);  // the left half is filled
            break;
        case PaneStatus::Failed:
            painter.setPen(QPen(colour, 2.2 * unit, Qt::SolidLine, Qt::RoundCap));
            painter.drawLine(disc.topLeft(), disc.bottomRight());
            painter.drawLine(disc.topRight(), disc.bottomLeft());
            break;
        case PaneStatus::Disconnected: painter.drawEllipse(disc); break;
        case PaneStatus::Queued:
        case PaneStatus::Idle:
            painter.setBrush(colour);
            painter.setPen(Qt::NoPen);
            for (int i = -1; i <= 1; ++i) painter.drawEllipse(rect.center() + QPointF(i * 4.2 * unit, 0), 1.4 * unit, 1.4 * unit);
            break;
    }
    painter.restore();
}

void drawMark(QPainter& painter, const QRectF& rect, Mark mark) {
    const qreal unit = std::min(rect.width(), rect.height()) / 16.0;
    const QPointF c = rect.center();
    const QColor colour = painter.pen().color();
    const auto at = [&](qreal x, qreal y) { return c + QPointF(x * unit, y * unit); };
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    switch (mark) {
        case Mark::Document:
            painter.setPen(QPen(colour, 1.4 * unit, Qt::SolidLine, Qt::RoundCap));
            painter.setBrush(Qt::NoBrush);
            painter.drawRect(QRectF(at(-4, -5.2), at(4, 5.2)));
            for (const qreal y : {-2.2, 0.2, 2.6}) painter.drawLine(at(-2, y), at(2, y));
            break;
        case Mark::NewOutput:
            painter.setPen(QPen(colour, 2.4 * unit, Qt::SolidLine, Qt::RoundCap));
            painter.drawLine(at(0, -4.5), at(0, 1));
            painter.setPen(Qt::NoPen);
            painter.setBrush(colour);
            painter.drawEllipse(at(0, 4.6), 1.5 * unit, 1.5 * unit);
            break;
        case Mark::Idle:
            painter.setPen(QPen(colour, 1.4 * unit, Qt::SolidLine, Qt::RoundCap));
            painter.setBrush(Qt::NoBrush);
            painter.drawEllipse(c, 5.2 * unit, 5.2 * unit);
            painter.drawLine(c, at(0, -3.2));
            painter.drawLine(c, at(2.4, 1.2));
            break;
        case Mark::Locked: {
            painter.setPen(Qt::NoPen);
            painter.setBrush(colour);
            painter.drawRoundedRect(QRectF(at(-4.5, -0.8), at(4.5, 5.6)), unit, unit);
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen(colour, 1.6 * unit));
            QPainterPath bow(at(-2.8, -0.8));
            bow.lineTo(at(-2.8, -2.6));
            bow.arcTo(QRectF(at(-2.8, -5.4), at(2.8, 0.2)), 180, -180);
            bow.lineTo(at(2.8, -0.8));
            painter.drawPath(bow);
            break;
        }
    }
    painter.restore();
}

int markSlots(const PaneMarks& m) { return 1 + (m.newOutput ? 1 : 0) + (m.idleMinutes > 0 ? 1 : 0) + (m.locked ? 1 : 0); }

QIcon marksIcon(PaneStatus status, const PaneMarks& marks) { return QIcon(new MarksIconEngine(status, marks)); }

QString marksText(PaneStatus status, const PaneMarks& marks, TabColor color) {
    QStringList parts{marks.document ? tr("Text") : QString::fromLatin1(st::workspace::toString(status))};
    if (marks.newOutput) parts << tr("new output");
    if (marks.idleMinutes > 0) parts << tr("idle for %1 minutes").arg(marks.idleMinutes);
    if (marks.locked) parts << tr("locked");
    if (color != TabColor::None) parts << tr("tab colour %1").arg(tabColorName(color).toLower());
    return parts.join(QStringLiteral(", "));
}

QString tabColorName(TabColor color) {
    switch (color) {
        case TabColor::None: return tr("(none)");
        case TabColor::Red: return tr("Red");
        case TabColor::Orange: return tr("Orange");
        case TabColor::Yellow: return tr("Yellow");
        case TabColor::Green: return tr("Green");
        case TabColor::Teal: return tr("Teal");
        case TabColor::Blue: return tr("Blue");
        case TabColor::Purple: return tr("Purple");
        case TabColor::Grey: return tr("Grey");
    }
    return {};
}

QColor tabColorValue(TabColor color) {
    const bool dark = darkScheme();
    switch (color) {
        case TabColor::None: return {};
        case TabColor::Red: return dark ? QColor(0xff, 0x6b, 0x63) : QColor(0xc4, 0x1e, 0x2a);
        case TabColor::Orange: return dark ? QColor(0xff, 0x9f, 0x45) : QColor(0xbc, 0x4c, 0x00);
        case TabColor::Yellow: return dark ? QColor(0xf2, 0xcc, 0x3a) : QColor(0x8a, 0x6d, 0x00);
        case TabColor::Green: return dark ? QColor(0x4c, 0xc3, 0x62) : QColor(0x1a, 0x7f, 0x37);
        case TabColor::Teal: return dark ? QColor(0x3c, 0xc8, 0xbe) : QColor(0x0b, 0x7a, 0x75);
        case TabColor::Blue: return dark ? QColor(0x6c, 0xb0, 0xff) : QColor(0x09, 0x5f, 0xca);
        case TabColor::Purple: return dark ? QColor(0xc8, 0x9b, 0xff) : QColor(0x7a, 0x3f, 0xc9);
        case TabColor::Grey: return dark ? QColor(0xa8, 0xa8, 0xa8) : QColor(0x66, 0x66, 0x66);
    }
    return {};
}

QIcon tabColorIcon(TabColor color) {
    if (color == TabColor::None) return {};
    QPixmap pm(16, 16);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setPen(Qt::NoPen);
    p.setBrush(tabColorValue(color));
    p.drawRoundedRect(QRectF(1, 3, 14, 10), 2, 2);
    return QIcon(pm);
}

}  // namespace st::ui
