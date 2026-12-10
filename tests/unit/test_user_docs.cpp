// Phase 11 part 7: the user documentation matches the application. Every menu path written as **Menu > Command** and
// every key written as <kbd>...</kbd> in docs/user/*.md and SECURITY.md must exist: menu paths in the main window's menu
// bar (with a session manager, without --diagnostics), keys as a default of the shortcut registry or as the shortcut of
// a menu command. The shortcut table in docs/user/shortcuts.md must give each command its actual default key.
#include <QAction>
#include <QDir>
#include <QFile>
#include <QMenu>
#include <QMenuBar>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>
#include <QtTest>

#include "app/Settings.h"
#include "security/InMemoryCredentialStore.h"
#include "sessions/SessionManager.h"
#include "ui/MainWindow.h"
#include "ui/ShortcutRegistry.h"

using namespace st::ui;

namespace {

QString clean(QString text) {
    const qsizetype tab = text.indexOf(QLatin1Char('\t'));
    if (tab >= 0) text.truncate(tab);
    text.remove(QLatin1Char('&'));
    return text.trimmed();
}

void collect(QMenu* menu, const QString& prefix, QSet<QString>& paths, QMap<QString, QStringList>& keysByCommand) {
    for (QAction* a : menu->actions()) {
        if (a->isSeparator() || !a->isVisible()) continue;
        const QString text = clean(a->text());
        if (text.isEmpty()) continue;
        const QString path = prefix + QStringLiteral(" > ") + text;
        paths.insert(path);
        for (const QKeySequence& k : a->shortcuts()) keysByCommand[text] << k.toString(QKeySequence::PortableText);
        if (a->menu() != nullptr) collect(a->menu(), path, paths, keysByCommand);
    }
}

QString portable(const QString& text) { return QKeySequence(text, QKeySequence::PortableText).toString(QKeySequence::PortableText); }

}  // namespace

class UserDocsTest : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;

private slots:
    void documentedMenusAndShortcutsExist() {
        auto opened = st::sessions::SessionManager::open(std::filesystem::path(m_dir.path().toStdWString()) / L"docs.db",
                                                         std::make_shared<st::security::InMemoryCredentialStore>());
        QVERIFY(opened.ok());
        auto manager = std::move(opened).value();
        st::app::Settings settings(m_dir.filePath(QStringLiteral("docs.ini")));
        MainWindow w(settings);
        w.setSessionManager(manager.get());

        QSet<QString> paths;
        QMap<QString, QStringList> keysByCommand;
        for (QAction* top : w.menuBar()->actions()) {
            if (!top->isVisible() || top->menu() == nullptr) continue;
            const QString title = clean(top->text());
            paths.insert(title);
            collect(top->menu(), title, paths, keysByCommand);
        }
        QSet<QString> knownKeys;
        QMap<QString, QStringList> defaultsByCommand;
        for (const ActionDef& def : actionDefs()) {
            for (const QKeySequence& k : def.keys) {
                knownKeys.insert(k.toString(QKeySequence::PortableText));
                defaultsByCommand[QString::fromLatin1(def.text)] << k.toString(QKeySequence::PortableText);
            }
        }
        for (const QStringList& keys : keysByCommand) {
            for (const QString& k : keys) knownKeys.insert(k);
        }

        QStringList files;
        for (const QString& f : QDir(QStringLiteral(ST_DOCS_DIR "/docs/user")).entryList({QStringLiteral("*.md")}, QDir::Files)) {
            files << QStringLiteral(ST_DOCS_DIR "/docs/user/") + f;
        }
        files << QStringLiteral(ST_DOCS_DIR "/SECURITY.md");
        QVERIFY(files.size() >= 12);

        const QRegularExpression bold(QStringLiteral(R"(\*\*([^*]+?)\*\*)"));
        const QRegularExpression kbd(QStringLiteral(R"(<kbd>([^<]+)</kbd>)"));
        const QRegularExpression row(QStringLiteral(R"(^\|\s*([^|]+?)\s*\|\s*<kbd>([^<]+)</kbd>\s*\|)"));
        const QSet<QString> notPaths = {QStringLiteral("Menu > Command")};  // the convention example in README.md
        int pathCount = 0, keyCount = 0, rowCount = 0;
        QStringList problems;
        for (const QString& file : files) {
            QFile f(file);
            QVERIFY2(f.open(QIODevice::ReadOnly), qPrintable(file));
            const QString text = QString::fromUtf8(f.readAll());
            const QString name = QFileInfo(file).fileName();
            // Bold spans can wrap lines in Markdown: join the line breaks inside them.
            for (auto it = bold.globalMatch(text); it.hasNext();) {
                QString span = it.next().captured(1).simplified();
                if (!span.contains(QStringLiteral(" > ")) || notPaths.contains(span)) continue;
                ++pathCount;
                if (!paths.contains(span)) problems << QStringLiteral("%1: menu path \"%2\" does not exist").arg(name, span);
            }
            for (auto it = kbd.globalMatch(text); it.hasNext();) {
                const QString key = it.next().captured(1).trimmed();
                ++keyCount;
                if (!knownKeys.contains(portable(key))) problems << QStringLiteral("%1: key <kbd>%2</kbd> is not a shortcut").arg(name, key);
            }
            if (name != QStringLiteral("shortcuts.md")) continue;
            for (const QString& line : text.split(QLatin1Char('\n'))) {
                const auto m = row.match(line);
                if (!m.hasMatch()) continue;
                ++rowCount;
                const QString command = m.captured(1);
                const QString key = portable(m.captured(2));
                QStringList actual = defaultsByCommand.value(command);
                if (actual.isEmpty()) actual = keysByCommand.value(command);
                if (actual.isEmpty()) {
                    // "Refresh (Sessions menu)": a menu command named before the parenthesis.
                    actual = keysByCommand.value(command.section(QStringLiteral(" ("), 0, 0));
                }
                if (command.startsWith(QStringLiteral("Select Tab 1 to"))) actual = defaultsByCommand.value(QStringLiteral("Select Tab 1"));
                if (!actual.contains(key)) {
                    problems << QStringLiteral("shortcuts.md: \"%1\" is documented as %2, the application has %3")
                                    .arg(command, key, actual.isEmpty() ? QStringLiteral("no such command") : actual.join(QStringLiteral(", ")));
                }
            }
        }
        qInfo("checked %d menu paths, %d keys, %d shortcut-table rows in %d files", pathCount, keyCount, rowCount,
              static_cast<int>(files.size()));
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join(QLatin1Char('\n'))));
        QVERIFY(pathCount > 50 && keyCount > 20 && rowCount > 15);
    }
};

QTEST_MAIN(UserDocsTest)
#include "test_user_docs.moc"
