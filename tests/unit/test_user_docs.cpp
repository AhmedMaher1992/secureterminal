// Phase 11 part 7: the user documentation matches the application. Every menu path written as **Menu > Command** and
// every key written as <kbd>...</kbd> in docs/user/*.md and SECURITY.md must exist: menu paths in the main window's menu
// bar (with a session manager, without --diagnostics), keys as a default of the shortcut registry or as the shortcut of
// a menu command. The shortcut table in docs/user/shortcuts.md must give each command its actual default key.
#include <QAbstractButton>
#include <QAction>
#include <QCheckBox>
#include <QLabel>
#include <QDir>
#include <QFile>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>
#include <QtTest>

#include "app/Settings.h"
#include "security/InMemoryCredentialStore.h"
#include "sessions/SessionManager.h"
#include "ui/MainWindow.h"
#include "ui/OptionsDialog.h"
#ifdef ST_HAVE_SSH
#include "ui/KeyGenDialog.h"
#include "ui/SftpBrowser.h"
#include "ui/UnsavedEdits.h"
#endif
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

    // Phase 12: every relative link in an installed document resolves to another installed file, with the layout the
    // install rules use (st-installed-docs.txt, written by cmake/StInstall.cmake). rc1 shipped docs/README.md with a link
    // to ../../SECURITY.md, which points outside the installed folder.
    // Phase 12: the user guide covers key generation and upload, remote editing and crash records, with the names the
    // program shows (buttons, context-menu items, Options fields), and the technical pages are linked.
    void phase12FeaturesAreDocumentedWithTheirNames() {
        const auto read = [](const QString& rel) {
            QFile f(QStringLiteral(ST_DOCS_DIR "/") + rel);
            return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()).simplified() : QString();
        };
        const QString keys = read(QStringLiteral("docs/user/ssh-keys-agent.md"));
        const QString sftp = read(QStringLiteral("docs/user/sftp.md"));
        const QString trouble = read(QStringLiteral("docs/user/troubleshooting.md"));
        QVERIFY(!keys.isEmpty() && !sftp.isEmpty() && !trouble.isEmpty());
        QStringList problems;
        const auto mention = [&](const QString& doc, const QString& docName, const QString& text) {
            if (!doc.contains(text)) problems << QStringLiteral("%1 does not mention \"%2\"").arg(docName, text);
        };
#ifdef ST_HAVE_SSH
        // Key generation dialog: the controls the guide names exist with these texts.
        KeyGenDialog dialog({{QStringLiteral("1"), QStringLiteral("server")}});
        QStringList dialogTexts;
        for (const auto* b : dialog.findChildren<QAbstractButton*>()) dialogTexts << clean(b->text());
        for (const QString& t : {QStringLiteral("Install on Server..."), QStringLiteral("Generate")}) {
            if (!dialogTexts.contains(t)) problems << QStringLiteral("the key dialog has no button \"%1\"").arg(t);
            mention(keys, QStringLiteral("ssh-keys-agent.md"), t);
        }
        const QString noEncrypt = clean(dialog.noPassphraseBox()->text());
        if (!noEncrypt.startsWith(QStringLiteral("Do not encrypt the private key"))) problems << QStringLiteral("check box text changed: ") + noEncrypt;
        mention(keys, QStringLiteral("ssh-keys-agent.md"), QStringLiteral("Do not encrypt the private key"));
        mention(keys, QStringLiteral("ssh-keys-agent.md"), QStringLiteral("authorized_keys"));
        // SFTP browser: the right-click items the guides name.
        SftpBrowser browser;
        const QStringList menu = browser.contextMenuTexts();
        for (const QString& t : {QStringLiteral("Edit"), QStringLiteral("Install public key...")}) {
            if (!menu.contains(t)) problems << QStringLiteral("the SFTP context menu has no \"%1\" (it has: %2)").arg(t, menu.join(QStringLiteral(", ")));
        }
        mention(sftp, QStringLiteral("sftp.md"), QStringLiteral("**Edit**"));
        mention(keys, QStringLiteral("ssh-keys-agent.md"), QStringLiteral("Install public key..."));
#endif
        // Options field for the editor.
        st::app::Settings settings(m_dir.filePath(QStringLiteral("p12.ini")));
        OptionsDialog options(settings.uiOptions(), nullptr);
        QStringList labels;
        for (const auto* l : options.findChildren<QLabel*>()) labels << clean(l->text());
        if (!labels.contains(QStringLiteral("Editor for remote files:"))) problems << QStringLiteral("Options has no \"Editor for remote files\" field");
        mention(sftp, QStringLiteral("sftp.md"), QStringLiteral("Editor for remote files"));
        // Crash records: the file names the handler writes.
        mention(trouble, QStringLiteral("troubleshooting.md"), QStringLiteral("crash-<date>-<number>.txt"));
        mention(trouble, QStringLiteral("troubleshooting.md"), QStringLiteral("crash-<date>-<number>.dmp"));
        // Technical pages exist and are linked from their area's architecture page (or SECURITY.md).
        const struct {
            const char* page;
            const char* from;
            const char* link;
        } pages[] = {{"docs/ssh/keys.md", "docs/ssh/architecture.md", "(keys.md)"},
                     {"docs/sftp/remote-editing.md", "docs/sftp/architecture.md", "(remote-editing.md)"},
                     {"docs/windows/crash-records.md", "docs/architecture.md", "(windows/crash-records.md)"}};
        for (const auto& p : pages) {
            if (read(QString::fromLatin1(p.page)).isEmpty()) problems << QStringLiteral("%1 is missing").arg(QString::fromLatin1(p.page));
            if (!read(QString::fromLatin1(p.from)).contains(QString::fromLatin1(p.link))) {
                problems << QStringLiteral("%1 does not link %2").arg(QString::fromLatin1(p.from), QString::fromLatin1(p.page));
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join(QLatin1Char('\n'))));
    }

    // Phase 13: what the rc2 review changed is in the guide with the words the program uses.
    void phase14ChangesAreDocumented() {
        const auto read = [](const QString& rel) {
            QFile f(QStringLiteral(ST_DOCS_DIR "/") + rel);
            return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()).simplified() : QString();
        };
        // 2.1 to 2.3: what happens to the permissions of replaced files, and how the user learns that they were lost.
        const QString sftp = read(QStringLiteral("docs/user/sftp.md"));
        QVERIFY(sftp.contains(QStringLiteral("keeps its permissions, on the server and on this computer")));
        QVERIFY(sftp.contains(QStringLiteral("refuses to restore them, the status bar says so")));
        // 3.1: what was never checked by a person is said in the README and in the user guide.
        for (const QString& page : {QStringLiteral("README.md"), QStringLiteral("docs/user/README.md")}) {
            const QString text = read(page);
            const qsizetype at = text.indexOf(QStringLiteral("## Known limitations"));
            QVERIFY2(at >= 0, qPrintable(page));
            const QString section = text.mid(at, 2200);
            for (const QString& t : {QStringLiteral("never checked by a person"), QStringLiteral("screen reader"), QStringLiteral("physical high-DPI monitor"),
                                     QStringLiteral("serial hardware"), QStringLiteral("Windows OpenSSH agent and Pageant"), QStringLiteral("Docker")}) {
                QVERIFY2(section.contains(t, Qt::CaseInsensitive), qPrintable(page + QStringLiteral(": ") + t));
            }
        }
        QVERIFY(read(QStringLiteral("SECURITY.md")).contains(QStringLiteral("## Supported versions")));
    }

    // Phase 15: the option names the page gives are the ones the Options dialog shows.
    void phase15OptionsAreDocumentedWithTheirNames() {
        QFile f(QStringLiteral(ST_DOCS_DIR "/docs/user/quick-access.md"));
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QString page = QString::fromUtf8(f.readAll()).simplified();
        st::ui::OptionsDialog dialog(st::app::UiOptions{}, nullptr);
        QStringList shown;
        for (const auto* box : dialog.findChildren<QCheckBox*>()) shown << clean(box->text());
        for (const QString& t : {QStringLiteral("Remember recent connections"), QStringLiteral("Minimise to the notification area"),
                                 QStringLiteral("Closing the last window keeps SecureTerminal in the notification area")}) {
            QVERIFY2(page.contains(t), qPrintable(t));
            QVERIFY2(std::any_of(shown.begin(), shown.end(), [&](const QString& s) { return s.startsWith(t); }), qPrintable(shown.join(QLatin1Char('\n'))));
        }
    }

    void phase13ChangesAreDocumented() {
        const auto read = [](const QString& rel) {
            QFile f(QStringLiteral(ST_DOCS_DIR "/") + rel);
            return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()).simplified() : QString();
        };
        const QString keys = read(QStringLiteral("docs/user/ssh-keys-agent.md"));
        const QString sftp = read(QStringLiteral("docs/user/sftp.md"));
        QStringList problems;
        const auto mention = [&](const QString& doc, const QString& docName, const QString& text) {
            if (!doc.contains(text)) problems << QStringLiteral("%1 does not mention \"%2\"").arg(docName, text);
        };
        // 3.2 and 3.3: unsigned downloads, how to check them, and the LGPL sources.
        const QString start = read(QStringLiteral("docs/user/getting-started.md"));
        const QString security = read(QStringLiteral("SECURITY.md"));
        const QString notices = read(QStringLiteral("THIRD-PARTY-NOTICES.txt"));
        for (const QString& t : {QStringLiteral("not code-signed"), QStringLiteral("**More info**"), QStringLiteral("**Run anyway**"),
                                 QStringLiteral("SHA256SUMS.txt"), QStringLiteral("Get-FileHash"), QStringLiteral("ssh.dll"),
                                 QStringLiteral("platforms\\qwindows.dll")}) {
            mention(start, QStringLiteral("getting-started.md"), t);
        }
        mention(security, QStringLiteral("SECURITY.md"), QStringLiteral("not code-signed"));
        mention(security, QStringLiteral("SECURITY.md"), QStringLiteral("SHA256SUMS.txt"));
        mention(notices, QStringLiteral("THIRD-PARTY-NOTICES.txt"), QStringLiteral("third-party-sources.zip"));
        mention(notices, QStringLiteral("THIRD-PARTY-NOTICES.txt"), QStringLiteral("qtbase-everywhere-src-6.8.3.tar.xz"));
        // 2.4: the key container libssh writes, and how to re-encrypt it with more rounds.
        mention(keys, QStringLiteral("ssh-keys-agent.md"), QStringLiteral("aes128-cbc"));
        mention(keys, QStringLiteral("ssh-keys-agent.md"), QStringLiteral("ssh-keygen -p -a 100 -f"));
#ifdef ST_HAVE_SSH
        // 1.2: the question about edited files that were not uploaded, with the buttons the box shows.
        QMessageBox* box = st::ui::askAboutUnsavedEdits(nullptr, {}, QString(), [](const st::ui::UnsavedEditsAnswer&) {});
        for (const auto* b : box->buttons()) {
            const QString t = clean(b->text());
            if (t == QStringLiteral("Cancel")) continue;
            mention(sftp, QStringLiteral("sftp.md"), QStringLiteral("**%1**").arg(t));
        }
        box->setAttribute(Qt::WA_DeleteOnClose, false);
        box->close();
        delete box;
        QMessageBox* offer = st::ui::offerRecoveredEdits(nullptr, {{QString(), QString(), QString(), QStringLiteral("x.txt"), false}});
        for (const auto* b : offer->buttons()) mention(sftp, QStringLiteral("sftp.md"), QStringLiteral("**%1**").arg(clean(b->text())));
        offer->setAttribute(Qt::WA_DeleteOnClose, false);
        offer->close();
        delete offer;
#endif
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join(QLatin1Char('\n'))));
    }

    void installedDocumentLinksResolve() {
        QFile map(QStringLiteral(ST_BINARY_DIR "/st-installed-docs.txt"));
        QVERIFY2(map.open(QIODevice::ReadOnly), "st-installed-docs.txt missing: configure with the install rules");
        QMap<QString, QString> installedToSource;
        for (const QByteArray& raw : map.readAll().split('\n')) {
            const QString line = QString::fromUtf8(raw).trimmed();
            if (line.isEmpty()) continue;
            installedToSource.insert(line.section(QLatin1Char('|'), 1), line.section(QLatin1Char('|'), 0, 0));
        }
        QVERIFY(installedToSource.size() >= 14);
        QVERIFY(installedToSource.values().contains(QStringLiteral("SECURITY.md")));
        // Other installed files that are not Markdown.
        QSet<QString> installed(installedToSource.keyBegin(), installedToSource.keyEnd());
        installed << QStringLiteral("LICENSE.txt") << QStringLiteral("THIRD-PARTY-NOTICES.txt");

        const QRegularExpression link(QStringLiteral(R"(\]\(([^)\s]+)\))"));
        int links = 0;
        QStringList problems;
        for (auto it = installedToSource.cbegin(); it != installedToSource.cend(); ++it) {
            QFile f(QStringLiteral(ST_DOCS_DIR "/") + it.value());
            QVERIFY2(f.open(QIODevice::ReadOnly), qPrintable(it.value()));
            const QString text = QString::fromUtf8(f.readAll());
            const QString dir = QFileInfo(it.key()).path();
            for (auto m = link.globalMatch(text); m.hasNext();) {
                QString target = m.next().captured(1);
                if (target.startsWith(QLatin1Char('#')) || target.contains(QStringLiteral("://")) || target.startsWith(QStringLiteral("mailto:"))) continue;
                target = target.section(QLatin1Char('#'), 0, 0);
                ++links;
                const QString resolved = QDir::cleanPath(dir == QStringLiteral(".") ? target : dir + QLatin1Char('/') + target);
                if (resolved.startsWith(QStringLiteral("..")) || !installed.contains(resolved)) {
                    problems << QStringLiteral("%1 (installed as %2): link \"%3\" resolves to \"%4\", not an installed file")
                                    .arg(it.value(), it.key(), target, resolved);
                }
            }
        }
        qInfo("checked %d relative links in %d installed documents", links, static_cast<int>(installedToSource.size()));
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join(QLatin1Char('\n'))));
        QVERIFY(links > 10);
    }
};

QTEST_MAIN(UserDocsTest)
#include "test_user_docs.moc"
