#pragma once
// Phase 15: contrast of a small mark (an icon, an arrow) against its background as it was really painted, for the
// gallery and test_theme_ui. The background is the most frequent colour in the rectangle; the mark's contrast is the one
// reached by at least `kPixels` pixels, so a single antialiased pixel does not decide and a missing mark gives 1:1.
#include <QColor>
#include <QImage>
#include <QRect>
#include <QStyleOptionToolButton>
#include <QToolButton>
#include <QWidget>
#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <vector>

namespace contrast {

constexpr int kPixels = 6;

inline double luminance(QRgb c) {
    const auto channel = [](int v) {
        const double s = v / 255.0;
        return s <= 0.03928 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * channel(qRed(c)) + 0.7152 * channel(qGreen(c)) + 0.0722 * channel(qBlue(c));
}
inline double ratio(QRgb a, QRgb b) {
    const double la = luminance(a), lb = luminance(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

/// `rect` in the image's own pixels.
inline double ofMark(const QImage& image, const QRect& rect) {
    const QRect r = rect.intersected(image.rect());
    if (r.isEmpty()) return 1.0;
    std::map<QRgb, int> count;
    for (int y = r.top(); y <= r.bottom(); ++y) {
        for (int x = r.left(); x <= r.right(); ++x) ++count[image.pixel(x, y) | 0xff000000u];
    }
    const QRgb background = std::max_element(count.begin(), count.end(), [](const auto& a, const auto& b) { return a.second < b.second; })->first;
    std::vector<double> ratios;
    for (const auto& [colour, n] : count) ratios.insert(ratios.end(), static_cast<std::size_t>(n), ratio(colour, background));
    std::sort(ratios.begin(), ratios.end(), std::greater<>());
    return ratios.size() < static_cast<std::size_t>(kPixels) ? 1.0 : ratios[kPixels - 1];
}

/// The part `rect` of `widget` (device-independent pixels) as painted inside its window.
inline double ofWidget(QWidget* widget, QRect rect = {}) {
    if (rect.isNull()) rect = widget->rect();
    QWidget* window = widget->window();
    const QImage image = window->grab().toImage().convertToFormat(QImage::Format_RGB32);
    const qreal dpr = image.devicePixelRatio();
    const QPoint at = widget->mapTo(window, rect.topLeft());
    return ofMark(image, QRect(qRound(at.x() * dpr), qRound(at.y() * dpr), qRound(rect.width() * dpr), qRound(rect.height() * dpr)));
}

struct Mark {
    QString name;
    double ratio = 0;
};

/// Every small mark of the window that a person has to find to use it: the float and close buttons of docks, the menu
/// arrow of tool buttons, and widgets that carry the property "stMark" (their own icon). Only what is on the screen: Qt
/// counts a dock behind another one's tab as visible, but places it outside the window.
inline std::vector<Mark> marksOf(QWidget* window) {
    std::vector<Mark> out;
    for (QWidget* w : window->findChildren<QWidget*>()) {
        if (!w->isVisible() || w->window() != window || !w->isEnabled() || w->visibleRegion().isEmpty()) continue;
        const QString owner = w->parentWidget() != nullptr ? w->parentWidget()->objectName() : QString();
        if (w->objectName().startsWith(QStringLiteral("qt_dockwidget_"))) {
            out.push_back({owner + QLatin1Char('/') + w->objectName(), ofWidget(w)});
        } else if (w->property("stMark").isValid()) {
            out.push_back({w->objectName(), ofWidget(w)});
        } else if (auto* tool = qobject_cast<QToolButton*>(w); tool != nullptr && tool->popupMode() == QToolButton::MenuButtonPopup) {
            QStyleOptionToolButton option;
            option.initFrom(tool);
            option.subControls = QStyle::SC_All;
            option.features = QStyleOptionToolButton::MenuButtonPopup | QStyleOptionToolButton::HasMenu;
            option.toolButtonStyle = tool->toolButtonStyle();
            option.text = tool->text();
            const QRect arrow = tool->style()->subControlRect(QStyle::CC_ToolButton, &option, QStyle::SC_ToolButtonMenu, tool);
            out.push_back({owner + QStringLiteral("/menu arrow of \"") + tool->text() + QLatin1Char('"'), ofWidget(tool, arrow)});
        }
    }
    return out;
}

/// WCAG 2.1, 1.4.11: what is needed to identify a control has at least this contrast.
constexpr double kMinimum = 3.0;

}  // namespace contrast
