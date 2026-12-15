// Phase 15: marks and themes. The float and close buttons of the docks and the menu arrow of the button bar have at
// least 3:1 contrast (WCAG 2.1, 1.4.11) in a light and in a dark palette, and follow a change at run time. The gallery
// measures the same marks with the real Windows style.
#include <QApplication>
#include <QDockWidget>
#include <QLineEdit>
#include <QPalette>
#include <QStyle>
#include <QToolButton>
#include <QtTest>
#include <set>

#include "app/Settings.h"
#include "gallery/Contrast.h"
#include "security/InMemoryCredentialStore.h"
#include "sessions/SessionManager.h"
#include "ui/AppStyle.h"
#include "ui/ButtonBar.h"
#include "ui/MainWindow.h"

using namespace st::ui;

namespace {

QPalette paletteOf(const QColor& window, const QColor& text) {
    QPalette p;
    for (auto role : {QPalette::Window, QPalette::Base, QPalette::Button, QPalette::AlternateBase}) p.setColor(role, window);
    for (auto role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText}) p.setColor(role, text);
    return p;
}

}  // namespace

class ThemeUiTest : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    std::unique_ptr<st::app::Settings> m_settings;
    std::unique_ptr<st::sessions::SessionManager> m_manager;

private slots:
    void init() {
        m_settings = std::make_unique<st::app::Settings>(m_dir.filePath(QStringLiteral("settings.ini")));
        auto opened = st::sessions::SessionManager::open(std::filesystem::path(m_dir.filePath(QStringLiteral("s.db")).toStdWString()),
                                                         std::make_shared<st::security::InMemoryCredentialStore>());
        QVERIFY(opened.ok());
        m_manager = std::move(opened).value();
    }
    void cleanup() {
        QApplication::setPalette(QPalette());
        m_manager.reset();
        m_settings.reset();
    }

    void dockButtonsAndMenuArrowsAreReadableInBothThemes() {
        MainWindow w(*m_settings);
        w.setSessionManager(m_manager.get());
        w.resize(1200, 800);
        w.show();
        QVERIFY(QTest::qWaitForWindowExposed(&w));
        struct Case {
            const char* name;
            QPalette palette;
        };
        // The second case is applied to the open window: the marks follow a change of the theme.
        for (const Case& c : {Case{"light", paletteOf(QColor(0xf3, 0xf3, 0xf3), Qt::black)}, Case{"dark", paletteOf(QColor(0x1e, 0x1e, 0x1e), Qt::white)}}) {
            QApplication::setPalette(c.palette);
            QTest::qWait(50);
            const auto marks = contrast::marksOf(&w);
            std::set<QString> names;
            for (const auto& m : marks) {
                names.insert(m.name);
                qInfo("%s: %s %.2f:1", c.name, qPrintable(m.name), m.ratio);
                QVERIFY2(m.ratio >= contrast::kMinimum, qPrintable(QStringLiteral("%1: %2 has %3:1").arg(QLatin1String(c.name), m.name).arg(m.ratio)));
            }
            // All three kinds were found: the check must not pass because nothing was measured.
            QVERIFY(names.count(QStringLiteral("sessionsDock/qt_dockwidget_closebutton")) == 1);
            QVERIFY(names.count(QStringLiteral("sessionsDock/qt_dockwidget_floatbutton")) == 1);
            QVERIFY(std::any_of(names.begin(), names.end(), [](const QString& n) { return n.startsWith(QStringLiteral("buttonBar/menu arrow")); }));
        }
    }

    void theMeasurementFindsAFaintMark() {
        // The measurement itself: a mark of nearly the background's colour, no mark at all, and a good one.
        const auto image = [](QRgb background, QRgb mark) {
            QImage i(20, 20, QImage::Format_RGB32);
            i.fill(background);
            for (int k = 4; k < 16; ++k) i.setPixel(k, k, mark);
            return i;
        };
        QVERIFY(contrast::ofMark(image(0xff1e1e1e, 0xff3a3a3a), QRect(0, 0, 20, 20)) < 1.6);
        QCOMPARE(contrast::ofMark(image(0xff1e1e1e, 0xff1e1e1e), QRect(0, 0, 20, 20)), 1.0);
        QVERIFY(contrast::ofMark(image(0xff1e1e1e, 0xffffffff), QRect(0, 0, 20, 20)) > 15);
    }

    // The button that clears a text field has a name for a screen reader, in every field that has one.
    void clearButtonsHaveAName() {
        MainWindow w(*m_settings);
        w.setSessionManager(m_manager.get());
        w.resize(1200, 800);
        w.show();
        QVERIFY(QTest::qWaitForWindowExposed(&w));
        int found = 0;
        for (QLineEdit* field : w.findChildren<QLineEdit*>()) {
            if (!field->isClearButtonEnabled()) continue;
            field->setText(QStringLiteral("x"));
            QTest::qWait(20);
            for (const QToolButton* b : field->findChildren<QToolButton*>()) {
                ++found;
                QVERIFY2(!b->accessibleName().isEmpty(), qPrintable(field->accessibleName()));
            }
            field->clear();
        }
        QVERIFY2(found >= 2, qPrintable(QString::number(found)));  // the connect bar and the session filter
    }

    void theStyleIsInstalledOnce() {
        installAppStyle();
        const QStyle* first = QApplication::style();
        installAppStyle();
        QCOMPARE(QApplication::style(), first);
    }
};

QTEST_MAIN(ThemeUiTest)
#include "test_theme_ui.moc"
