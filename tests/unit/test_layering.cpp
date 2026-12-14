// Phase 15: the layering of docs/architecture.md, checked in the source: which folder may not include which headers.
// Found by the Phase 14 review: sftp/SftpService.cpp included a Windows platform header.
#include <QDirIterator>
#include <QFile>
#include <QRegularExpression>
#include <QtTest>

class LayeringTest : public QObject {
    Q_OBJECT
private slots:
    void includesPointDownwardOnly_data() {
        QTest::addColumn<QString>("folder");
        QTest::addColumn<QString>("forbidden");
        const QString ui = QStringLiteral("^ui/");
        const QString uiPlatform = QStringLiteral("^(ui|platform)/");
        QTest::newRow("engine: the C++ standard library only") << "terminal/core" << QStringLiteral("^(ui|platform|app|sessions|storage|security|ssh|sftp|conn|xfer|shell|common)/|^Q[A-Z]|^windows\\.h");
        QTest::newRow("sftp: its own interface instead of the platform") << "sftp" << uiPlatform;
        QTest::newRow("workspace model") << "workspace" << QStringLiteral("^(ui|platform|sessions|storage|ssh|terminal|app)/|^QtWidgets|^QWidget");
        QTest::newRow("storage") << "storage" << QStringLiteral("^(ui|platform|sessions|ssh|app)/|^Q[A-Z]");
        QTest::newRow("security") << "security" << QStringLiteral("^(ui|platform|sessions|storage|app)/|^Q[A-Z]");
        QTest::newRow("forwarding") << "forwarding" << uiPlatform;
        QTest::newRow("sessions: no widgets") << "sessions" << ui + QStringLiteral("|^QWidget|^QDialog|^QMessageBox");
        QTest::newRow("ssh") << "ssh" << uiPlatform;
        QTest::newRow("platform: nothing above it but the interface it implements") << "platform" << QStringLiteral("^(ui|app|sessions|storage|ssh|workspace|terminal)/");
        QTest::newRow("app settings") << "app" << QStringLiteral("^(sessions|ssh|sftp|terminal)/");
    }
    void includesPointDownwardOnly() {
        QFETCH(QString, folder);
        QFETCH(QString, forbidden);
        const QString root = QStringLiteral(ST_SOURCE_DIR "/src/") + folder;
        static const QRegularExpression include(QStringLiteral("^\\s*#\\s*include\\s*[<\"]([^>\"]+)[>\"]"), QRegularExpression::MultilineOption);
        const QRegularExpression bad(forbidden);
        QVERIFY(bad.isValid());
        QStringList found;
        int files = 0;
        QDirIterator it(root, {QStringLiteral("*.h"), QStringLiteral("*.cpp")}, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            QFile f(it.next());
            if (folder == QLatin1String("app") && f.fileName().endsWith(QLatin1String("main.cpp"))) continue;  // the program itself puts the layers together
            QVERIFY(f.open(QIODevice::ReadOnly));
            ++files;
            auto m = include.globalMatch(QString::fromUtf8(f.readAll()));
            while (m.hasNext()) {
                const QString header = m.next().captured(1);
                if (bad.match(header).hasMatch()) found << QDir(root).relativeFilePath(f.fileName()) + QStringLiteral(": ") + header;
            }
        }
        QVERIFY(files > 0);
        QVERIFY2(found.isEmpty(), qPrintable(found.join(QStringLiteral(", "))));
    }
};

QTEST_APPLESS_MAIN(LayeringTest)
#include "test_layering.moc"
