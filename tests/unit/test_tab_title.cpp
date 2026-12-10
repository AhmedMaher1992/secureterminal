// Phase 12 part 2: tab titles. Windows console programs set the console title to the full path of the executable, which
// rc1 showed as the tab text. shortTabTitle shows the file name; the tooltip keeps the full title.
#include <QtTest>

#include "ui/TabTitle.h"

using st::ui::shortTabTitle;

class TabTitleTest : public QObject {
    Q_OBJECT

private slots:
    void shortens_data() {
        QTest::addColumn<QString>("title");
        QTest::addColumn<QString>("expected");
        QTest::newRow("cmd") << R"(C:\WINDOWS\system32\cmd.exe)" << "cmd";
        QTest::newRow("powershell") << R"(C:\WINDOWS\System32\WindowsPowerShell\v1.0\powershell.exe)" << "powershell";
        QTest::newRow("running command") << R"(C:\WINDOWS\system32\cmd.exe - ping localhost)" << "cmd - ping localhost";
        QTest::newRow("elevated") << R"(Administrator: C:\WINDOWS\system32\cmd.exe)" << "Administrator: cmd";
        QTest::newRow("forward slashes") << "D:/tools/bin/bash.exe" << "bash";
        QTest::newRow("unc") << R"(\\server\share\tools\run.cmd)" << "run.cmd";
        QTest::newRow("no extension") << R"(C:\Program Files\Git\usr\bin\bash)" << "bash";
        QTest::newRow("upper-case EXE") << R"(C:\X\TOOL.EXE)" << "TOOL";
        // Unchanged.
        QTest::newRow("ssh title") << "tester@host: ~/src" << "tester@host: ~/src";
        QTest::newRow("plain") << "Windows PowerShell" << "Windows PowerShell";
        QTest::newRow("posix path") << "/usr/bin/vim" << "/usr/bin/vim";
        QTest::newRow("drive root") << R"(C:\)" << R"(C:\)";
        QTest::newRow("empty") << "" << "";
        QTest::newRow("colon not a path") << "vim: notes.txt" << "vim: notes.txt";
    }
    void shortens() {
        QFETCH(QString, title);
        QFETCH(QString, expected);
        QCOMPARE(shortTabTitle(title), expected);
    }
};

QTEST_GUILESS_MAIN(TabTitleTest)
#include "test_tab_title.moc"
