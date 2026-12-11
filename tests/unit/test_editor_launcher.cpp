// Phase 12 part 5: the editor for remote files is started with CreateProcessW and the file as exactly one argument,
// never through a shell; the private edit folder is user-only; stale folders of a dead run are removed at start.
#include <windows.h>

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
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

    // Phase 13 (rc2 review 1.4): launchEditor itself refuses anything that is not an existing absolute .exe. A
    // hand-edited settings.ini could name a .cmd or .bat, which CreateProcessW would run through cmd.exe with the server's
    // file name on its command line. Nothing may run: the scripts would create a canary file.
    void scriptsAndRelativeProgramsAreRefused_data() {
        QTest::addColumn<QString>("program");
        QTest::addColumn<QString>("name");
        const QStringList names = {QStringLiteral("notes.txt"), QStringLiteral("my notes.txt"),
                                   QStringLiteral("a & b ^ c %PATH% !x! (y); z.txt"), QStringLiteral("résumé 日本.txt"),
                                   QStringLiteral("-x --help.txt"), QStringLiteral("deploy.bat")};
        for (const QString& program : {QStringLiteral("editor.cmd"), QStringLiteral("editor.bat"), QStringLiteral("EDITOR.CMD"),
                                       QStringLiteral("editor.exe.cmd"), QStringLiteral("editor.com")}) {
            for (const QString& n : names) QTest::newRow(qPrintable(program + QLatin1Char(' ') + n)) << program << n;
        }
    }
    void scriptsAndRelativeProgramsAreRefused() {
        QFETCH(QString, program);
        QFETCH(QString, name);
        QTemporaryDir dir;
        const QString canary = QDir::toNativeSeparators(dir.filePath(QStringLiteral("ran.txt")));
        const QString script = QDir::toNativeSeparators(dir.filePath(program));
        {
            QFile f(script);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(QStringLiteral("@echo ran %* > \"%1\"\r\n").arg(canary).toLocal8Bit());
        }
        const QString file = QDir::toNativeSeparators(dir.filePath(name));
        {
            QFile f(file);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("@echo PWNED > pwned.txt\r\n");
        }
        const auto r = launchEditor(script.toStdWString(), file.toStdWString());
        QVERIFY(r.error);
        QCOMPARE(r.processId, 0ul);
        QTest::qWait(300);  // a script started by mistake would have written its canary by now
        QVERIFY(!QFile::exists(canary));
        QVERIFY(!QFile::exists(dir.filePath(QStringLiteral("pwned.txt"))));
    }
    void relativeOrNonExecutableProgramsAreRefused() {
        QTemporaryDir dir;
        const QString file = QDir::toNativeSeparators(dir.filePath(QStringLiteral("x.txt")));
        QFile(file).open(QIODevice::WriteOnly);
        // A bare name or a relative path would be resolved against the current folder; a folder is not a program.
        for (const std::wstring& p : {std::wstring(L"notepad.exe"), std::wstring(L"..\\notepad.exe"), std::wstring(L"System32\\notepad.exe"),
                                      QDir::toNativeSeparators(dir.path()).toStdWString(), std::wstring(L"\\Windows\\notepad.exe")}) {
            const auto r = launchEditor(p, file.toStdWString());
            QVERIFY2(r.error, qPrintable(QString::fromStdWString(p)));
            QCOMPARE(r.processId, 0ul);
        }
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
        // Phase 13: its manifest says file.txt is the version that was downloaded (an empty file), so nothing is unsaved.
        writeManifest(stale, QStringLiteral("file.txt"), QCryptographicHash::hash({}, QCryptographicHash::Sha256));
        // A folder of a run before rc3 (no manifest) is not removed: whether its file was uploaded is not known.
        const QString old = temp.filePath(QStringLiteral("SecureTerminal-edit-testold%1").arg(QCoreApplication::applicationPid()));
        QVERIFY(QDir().mkpath(old + QStringLiteral("/1")));
        {
            QFile f(old + QStringLiteral("/1/notes.txt"));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("changed\n");
        }
        // And one whose file differs from its manifest's version.
        const QString changed = temp.filePath(QStringLiteral("SecureTerminal-edit-testchanged%1").arg(QCoreApplication::applicationPid()));
        QVERIFY(QDir().mkpath(changed + QStringLiteral("/7")));
        {
            QFile f(changed + QStringLiteral("/7/app.conf"));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("mine\n");
        }
        writeManifest(changed, QStringLiteral("app.conf"), QCryptographicHash::hash("theirs\n", QCryptographicHash::Sha256), QStringLiteral("7"));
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
        QVERIFY(QFileInfo::exists(old + QStringLiteral("/1/notes.txt")));
        QVERIFY(QFileInfo::exists(changed + QStringLiteral("/7/app.conf")));
        // Both are offered; saving copies puts them in the chosen folder (never over a file there) and removes the folders.
        QList<st::ui::UnsavedEdit> mine;
        for (const auto& e : st::ui::RemoteEditManager::recoverableEdits()) {
            if (e.localPath.startsWith(old) || e.localPath.startsWith(changed)) mine << e;
        }
        QCOMPARE(mine.size(), 2);
        for (const auto& e : mine) {
            if (e.name == QStringLiteral("app.conf")) {
                QVERIFY(e.baseKnown);
                QCOMPARE(e.remotePath, QStringLiteral("/etc/app.conf"));
                QCOMPARE(e.server, QStringLiteral("test server"));
            } else {
                QCOMPARE(e.name, QStringLiteral("notes.txt"));
                QVERIFY(!e.baseKnown);
            }
        }
        QTemporaryDir out;
        QVERIFY(QFile(out.filePath(QStringLiteral("notes.txt"))).open(QIODevice::WriteOnly));  // taken: "notes (2).txt"
        QVERIFY(st::ui::RemoteEditManager::saveRecoveredCopies(mine, out.path()).isEmpty());
        QFile copy(out.filePath(QStringLiteral("notes (2).txt")));
        QVERIFY(copy.open(QIODevice::ReadOnly));
        QCOMPARE(copy.readAll(), QByteArray("changed\n"));
        QVERIFY(QFileInfo::exists(out.filePath(QStringLiteral("app.conf"))));
        QVERIFY(!QFileInfo::exists(old));
        QVERIFY(!QFileInfo::exists(changed));
    }

    void discardedRecoveredFilesAreRemoved() {
        const QDir temp(QStandardPaths::writableLocation(QStandardPaths::TempLocation));
        const QString folder = temp.filePath(QStringLiteral("SecureTerminal-edit-testdiscard%1").arg(QCoreApplication::applicationPid()));
        QVERIFY(QDir().mkpath(folder + QStringLiteral("/2")));
        {
            QFile f(folder + QStringLiteral("/2/x.txt"));
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("mine\n");
        }
        writeManifest(folder, QStringLiteral("x.txt"), QCryptographicHash::hash("base\n", QCryptographicHash::Sha256), QStringLiteral("2"));
        QCOMPARE(st::ui::RemoteEditManager::removeStaleFolders(), 0);
        QList<st::ui::UnsavedEdit> mine;
        for (const auto& e : st::ui::RemoteEditManager::recoverableEdits()) {
            if (e.localPath.startsWith(folder)) mine << e;
        }
        QCOMPARE(mine.size(), 1);
        st::ui::RemoteEditManager::discardRecovered(mine);
        QVERIFY(!QFileInfo::exists(folder));
    }

    // Phase 13 (rc2 review 1.5): the clean-up never follows a junction or a symbolic link, neither as a candidate folder
    // nor inside one, so the folder a link points to (and its files) stays intact.
    void staleFolderCleanupNeverFollowsJunctions() {
        QTemporaryDir outside;
        const QString target = outside.filePath(QStringLiteral("target"));
        QVERIFY(QDir().mkpath(target));
        const QString canary = QDir(target).filePath(QStringLiteral("canary.txt"));
        QVERIFY(QFile(canary).open(QIODevice::WriteOnly));
        // in-use.lock inside the target: through a followed junction the lock test would delete it and go on.
        QVERIFY(QFile(QDir(target).filePath(QStringLiteral("in-use.lock"))).open(QIODevice::WriteOnly));

        const QDir temp(QStandardPaths::writableLocation(QStandardPaths::TempLocation));
        const QString pid = QString::number(QCoreApplication::applicationPid());
        // 1. The candidate itself is a junction.
        const QString link = temp.filePath(QStringLiteral("SecureTerminal-edit-testjunction") + pid);
        QVERIFY2(makeJunction(link, target), "mklink /J failed");
        // 2. A real stale folder that contains a junction to the target.
        const QString stale = temp.filePath(QStringLiteral("SecureTerminal-edit-testinner") + pid);
        QVERIFY(QDir().mkpath(stale));
        QVERIFY(makeJunction(QDir(stale).filePath(QStringLiteral("inner")), target));

        (void)st::ui::RemoteEditManager::removeStaleFolders();
        QVERIFY2(QFile::exists(canary), "the junction's target lost its files");
        QVERIFY(QFile::exists(QDir(target).filePath(QStringLiteral("in-use.lock"))));
        QVERIFY(!QFileInfo::exists(stale));  // the real folder is removed, its junction only as a link
        // The candidate junction is skipped (not ours to judge); remove the link itself, never its target.
        QVERIFY(RemoveDirectoryW(reinterpret_cast<const wchar_t*>(QDir::toNativeSeparators(link).utf16())));
        QVERIFY(QFile::exists(canary));
    }

private:
    static void writeManifest(const QString& folder, const QString& name, const QByteArray& base, const QString& sub = QStringLiteral("1")) {
        QFile f(QDir(folder).filePath(QStringLiteral("edits.json")));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(QStringLiteral("{\"format\":1,\"server\":\"test server\",\"files\":[{\"folder\":\"%1\",\"name\":\"%2\",\"remote\":\"/etc/%2\",\"base\":\"%3\"}]}")
                    .arg(sub, name, QString::fromLatin1(base.toHex()))
                    .toUtf8());
    }
    static bool makeJunction(const QString& link, const QString& target) {
        QProcess p;
        p.start(QStringLiteral("cmd.exe"), {QStringLiteral("/d"), QStringLiteral("/c"), QStringLiteral("mklink"), QStringLiteral("/J"),
                                             QDir::toNativeSeparators(link), QDir::toNativeSeparators(target)});
        return p.waitForFinished(15000) && p.exitCode() == 0 && QFileInfo(link).exists();
    }
};

QTEST_MAIN(TestEditorLauncher)
#include "test_editor_launcher.moc"
