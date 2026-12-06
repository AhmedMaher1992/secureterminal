#include <QtTest>

#include "app/AppPaths.h"
#include "app/Settings.h"

using namespace st;

class TestSettings : public QObject {
    Q_OBJECT
private slots:
    void pathsUnderRootAndCreation() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto paths = app::AppPaths::underRoot(dir.path());
        QVERIFY(paths.ensureExists());
        QVERIFY(QDir(paths.configDir).exists());
        QVERIFY(QDir(paths.dataDir).exists());
        QVERIFY(QDir(paths.logDir).exists());
        QVERIFY(paths.settingsFile().endsWith("settings.ini"));
    }

    void defaultsAndRoundTrip() {
        QTemporaryDir dir;
        const QString ini = dir.filePath("settings.ini");
        {
            app::Settings s(ini);
            QVERIFY(s.logLevel() == log::Level::Info);
            QVERIFY(s.windowGeometry().isEmpty());
            s.setLogLevel(log::Level::Debug);
            s.setWindowGeometry(QByteArray("geom"));
            s.sync();
        }
        app::Settings reloaded(ini);
        QVERIFY(reloaded.logLevel() == log::Level::Debug);
        QCOMPARE(reloaded.windowGeometry(), QByteArray("geom"));
    }

    void invalidLevelFallsBackToInfo() {
        QTemporaryDir dir;
        const QString ini = dir.filePath("settings.ini");
        QSettings raw(ini, QSettings::IniFormat);
        raw.setValue("logging/level", "bogus");
        raw.sync();
        app::Settings s(ini);
        QVERIFY(s.logLevel() == log::Level::Info);
    }
};

QTEST_MAIN(TestSettings)
#include "test_settings.moc"
