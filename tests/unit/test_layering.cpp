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

    // Phase 16: every place that opens a dialog was looked at: can it open without a user action, and then over a lock? The
    // decisions are in docs/security/locking.md ("Questions"). A new dialog changes a number here, so it is decided as well:
    // one that can open on its own goes through askUnlessLocked() or whenUnlocked() (ui/Question.h) and gets a test in
    // test_lock_questions.
    void everyDialogWasDecided() {
        const QMap<QString, int> decided = {
            {QStringLiteral("app/main.cpp"), 2},          {QStringLiteral("ui/AboutDialog.cpp"), 2},       {QStringLiteral("ui/ButtonBar.cpp"), 1},         {QStringLiteral("ui/CredentialSetsDialog.cpp"), 4},
            {QStringLiteral("ui/CommandPanel.cpp"), 3}, {QStringLiteral("ui/TextFileDialogs.cpp"), 3},
            {QStringLiteral("ui/ForwardingView.cpp"), 3}, {QStringLiteral("ui/KeyGenDialog.cpp"), 3},      {QStringLiteral("ui/MacroDialogs.cpp"), 5},      {QStringLiteral("ui/MainWindow.cpp"), 51},
            {QStringLiteral("ui/OptionsDialog.cpp"), 2},  {QStringLiteral("ui/OpenSshImportDialog.cpp"), 2}, {QStringLiteral("ui/ProfilesDialog.cpp"), 4},  {QStringLiteral("ui/Question.cpp"), 3},
            {QStringLiteral("ui/RemoteEditor.cpp"), 2},   {QStringLiteral("ui/Scratchpad.cpp"), 4},        {QStringLiteral("ui/SessionBrowser.cpp"), 11},   {QStringLiteral("ui/SessionEditorDialog.cpp"), 4},
            {QStringLiteral("ui/SftpBrowser.cpp"), 10},   {QStringLiteral("ui/SnapshotDialogs.cpp"), 3},   {QStringLiteral("ui/SshDialogs.cpp"), 8},        {QStringLiteral("ui/TerminalTransfer.cpp"), 5},
            {QStringLiteral("ui/UnsavedEdits.cpp"), 6},   {QStringLiteral("ui/WindowManager.cpp"), 1},     {QStringLiteral("ui/WorkspaceController.cpp"), 1}, {QStringLiteral("ui/WorkspaceView.cpp"), 1},
            {QStringLiteral("ui/terminal/TerminalView.cpp"), 2},
        };
        static const QRegularExpression call(QStringLiteral(
            "\\.exec\\(\\)|->exec\\(\\)|QMessageBox::(question|warning|information|critical|about)\\(|QInputDialog::get|QFileDialog::get|[bB]ox->open\\(\\)|dialog\\.open\\(\\)|askUnlessLocked\\("));
        const QString root = QStringLiteral(ST_SOURCE_DIR "/src");
        QMap<QString, int> found;
        QDirIterator it(root, {QStringLiteral("*.cpp")}, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            QFile f(it.next());
            QVERIFY(f.open(QIODevice::ReadOnly));
            const auto lines = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'));
            const auto n = std::count_if(lines.begin(), lines.end(), [](const QString& l) { return call.match(l).hasMatch(); });
            if (n > 0) found[QDir(root).relativeFilePath(f.fileName())] = static_cast<int>(n);
        }
        for (auto f = found.begin(); f != found.end(); ++f) {
            QVERIFY2(decided.value(f.key()) == f.value(), qPrintable(QStringLiteral("%1: %2 places open a dialog, %3 were decided; see docs/security/locking.md")
                                                                         .arg(f.key()).arg(f.value()).arg(decided.value(f.key()))));
        }
        QCOMPARE(found.size(), decided.size());
    }
};

QTEST_APPLESS_MAIN(LayeringTest)
#include "test_layering.moc"
