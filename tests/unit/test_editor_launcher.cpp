// Phase 12 part 5: the editor for remote files is started with CreateProcessW and the file as exactly one argument,
// never through a shell; the private edit folder is user-only; stale folders of a dead run are removed at start.
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

#include "platform/windows/EditorLauncher.h"
#include "platform/windows/PrivateFile.h"
#include "ui/RemoteEditor.h"

using namespace st::platform::win;

class TestEditorLauncher : public QObject {
    Q_OBJECT
private slots:
    void commandLineQuotesOneArgument() {
        QCOMPARE(editorCommandLine(L"C:\\Tools\\ed.exe", L"C:\\Temp\\a b.txt"), std::optional<std::wstring>(L"\"C:\\Tools\\ed.exe\" \"C:\\Temp\\a b.txt\""));
        QVERIFY(!editorCommandLine(L"C:\\ed.exe", L"C:\\Temp\\a\"b.txt"));   // a quote cannot be passed safely
        QVERIFY(!editorCommandLine(L"C:\\ed.exe", L"C:\\Temp\\dir\\"));       // would escape the closing quote
        QVERIFY(!editorCommandLine(L"C:\\ed.exe", L"C:\\Temp\\a\nb"));
        QVERIFY(!editorCommandLine(L"", L"C:\\Temp\\x"));
    }

    void probeReceivesExactlyTheFile_data() {
        QTest::addColumn<QString>("name");
        QTest::newRow("plain") << QStringLiteral("notes.txt");
        QTest::newRow("spaces") << QStringLiteral("my notes.txt");
        QTest::newRow("cmd metacharacters") << QStringLiteral("a & b ^ c %PATH% !x! (y); z.txt");
        QTest::newRow("unicode") << QStringLiteral("r\u00e9sum\u00e9 \u65e5\u672c.txt");
        QTest::newRow("looks like an option") << QStringLiteral("-x --help.txt");
        QTest::newRow("executable extension") << QStringLiteral("deploy.bat");
    }
    void probeReceivesExactlyTheFile() {
        QFETCH(QString, name);
        QTemporaryDir dir;
        const QString file = QDir::toNativeSeparators(dir.filePath(name));
        {
            QFile f(file);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("@echo PWNED > pwned.txt\r\n");  // if anything ran the file, this would appear
        }
        const auto r = launchEditor(QDir::toNativeSeparators(QStringLiteral(ST_ARGV_PROBE)).toStdWString(), file.toStdWString());
        QVERIFY2(!r.error, r.error ? r.error->describe().c_str() : "");
        QVERIFY(r.processId != 0);
        const QString args = file + QStringLiteral(".args");
        const auto contents = [&args] {
            QFile f(args);
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        };
        QTRY_VERIFY_WITH_TIMEOUT(contents().endsWith('\n'), 15000);
        const QStringList lines = QString::fromUtf8(contents()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        QCOMPARE(lines.value(0), QStringLiteral("1"));
        QCOMPARE(lines.value(1), file);
        QVERIFY(!QFile::exists(dir.filePath(QStringLiteral("pwned.txt"))));
    }

    void missingProgramIsAnError() {
        const auto r = launchEditor(L"C:\\does\\not\\exist.exe", L"C:\\Temp\\x.txt");
        QVERIFY(r.error);
        QCOMPARE(r.processId, 0ul);
    }

    void defaultEditorIsAProgram() {
        const auto editor = defaultTextEditor();
        QVERIFY(editor);
        qInfo("default text editor: %s", qPrintable(QString::fromStdWString(*editor)));
        QVERIFY(QString::fromStdWString(*editor).endsWith(QStringLiteral(".exe"), Qt::CaseInsensitive));
        QVERIFY(QFileInfo::exists(QString::fromStdWString(*editor)));
    }

    void privateDirectoryIsUserOnly() {
        QTemporaryDir parent;
        const QString folder = QDir::toNativeSeparators(parent.filePath(QStringLiteral("private")));
        QVERIFY(!createPrivateDirectory(folder.toStdWString()));
        std::string why;
        QVERIFY2(isUserOnlyFile(folder.toStdWString(), &why), why.c_str());
        QFile f(QDir(folder).filePath(QStringLiteral("inside.txt")));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.close();
        // Files created inside inherit the single user entry.
        QVERIFY2(isUserOnlyFile(QDir::toNativeSeparators(f.fileName()).toStdWString(), &why, true), why.c_str());
        QVERIFY(createPrivateDirectory(folder.toStdWString()));  // exists: refused
    }

    void staleFoldersAreRemoved() {
        const QDir temp(QStandardPaths::writableLocation(QStandardPaths::TempLocation));
        // A folder of a run that ended without cleaning up: no lock file held.
        const QString stale = temp.filePath(QStringLiteral("SecureTerminal-edit-teststale%1").arg(QCoreApplication::applicationPid()));
        QVERIFY(QDir().mkpath(stale + QStringLiteral("/1")));
        QFile(stale + QStringLiteral("/1/file.txt")).open(QIODevice::WriteOnly);
        QFile(stale + QStringLiteral("/in-use.lock")).open(QIODevice::WriteOnly);  // closed again: not held
        // (A live folder, whose lock is held, is kept: test_remote_edit_docker checks that while a file is open.)
        st::ui::RemoteEditManager live;
        live.hooks().report = [](const QString&, const QString&) {};
        st::sftp::SftpFileInfo info;
        info.name = "x.txt";
        info.type = st::sftp::SftpFileType::Regular;
        QVERIFY(!live.edit(info, *st::sftp::SftpPath::parse("/tmp/x.txt")));  // no connection: refused before any folder
        QVERIFY(live.folder().isEmpty());

        QVERIFY(st::ui::RemoteEditManager::removeStaleFolders() >= 1);
        QVERIFY(!QFileInfo::exists(stale));
    }
};

QTEST_MAIN(TestEditorLauncher)
#include "test_editor_launcher.moc"
