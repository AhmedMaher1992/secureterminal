// Session persistence benchmark: SessionManager and the browser tree model at 10 / 100 / 1000 saved sessions.
// Uses a throw-away database in the temp directory and an in-memory credential store.
// Usage: bench_sessions [--out file]   (prints a table; the Release numbers are recorded in docs/storage/performance.md)
#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QTemporaryDir>
#include <QTextStream>
#include <filesystem>

#include "security/InMemoryCredentialStore.h"
#include "sessions/SessionManager.h"
#include "ui/SessionBrowser.h"

using namespace st::sessions;

namespace {

double ms(const QElapsedTimer& t) { return static_cast<double>(t.nsecsElapsed()) / 1.0e6; }

SavedSession draft(int i, const Id& folder) {
    SavedSession s;
    s.name = "Server " + std::to_string(i);
    s.folderId = folder;
    s.protocol = Protocol::Ssh;
    s.ssh.host = "host" + std::to_string(i) + ".example.test";
    s.ssh.username = "user";
    return s;
}

}  // namespace

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QString outPath;
    for (int i = 1; i + 1 < argc; ++i) {
        if (QByteArray(argv[i]) == "--out") {
            outPath = QString::fromLocal8Bit(argv[i + 1]);
        }
    }
    QString report;
    QTextStream out(&report);
    out << "sessions | open+migrate | seed(total) | save one | loadAll(list) | tree build | lookup(find) | folder create | folder move | profiles\n";

    for (const int n : {10, 100, 1000}) {
        QTemporaryDir dir;
        const auto path = std::filesystem::path(dir.path().toStdWString()) / L"bench.db";
        auto store = std::make_shared<st::security::InMemoryCredentialStore>();
        QElapsedTimer t;

        t.start();
        auto opened = SessionManager::open(path, store);
        if (!opened.ok()) {
            return 2;
        }
        auto manager = std::move(opened).value();
        const double openMs = ms(t);

        // ~10 sessions per folder, so the tree has real depth.
        std::vector<Folder> folders;
        for (int f = 0; f < std::max(1, n / 10); ++f) {
            folders.push_back(manager->createFolder("Group " + std::to_string(f), std::nullopt).value());
        }
        t.restart();
        std::string lastName;
        for (int i = 0; i < n; ++i) {
            auto created = manager->createSession(draft(i, folders[static_cast<size_t>(i) % folders.size()].id));
            if (!created.ok()) {
                return 3;
            }
            lastName = created.value().name;
        }
        const double seedMs = ms(t);

        t.restart();
        (void)manager->createSession(draft(n + 1, folders.front().id));
        const double saveMs = ms(t);

        t.restart();
        auto sessions = manager->listSessions().value();
        auto allFolders = manager->listFolders().value();
        const double loadMs = ms(t);

        t.restart();
        st::ui::SessionTreeModel model;
        model.load(allFolders, sessions);
        const double treeMs = ms(t);

        t.restart();
        const auto found = manager->findSessions(lastName);
        const double findMs = ms(t);

        t.restart();
        auto extra = manager->createFolder("Extra", std::nullopt).value();
        const double folderMs = ms(t);
        t.restart();
        (void)manager->moveFolder(extra.id, folders.front().id);
        const double moveMs = ms(t);

        t.restart();
        (void)manager->listProfiles();
        const double profMs = ms(t);

        out << QString::number(n).rightJustified(8) << " | " << QString::number(openMs, 'f', 1) << " | "
            << QString::number(seedMs, 'f', 1) << " | " << QString::number(saveMs, 'f', 2) << " | "
            << QString::number(loadMs, 'f', 2) << " | " << QString::number(treeMs, 'f', 2) << " | "
            << QString::number(findMs, 'f', 2) << (found.ok() ? "" : "(!)") << " | " << QString::number(folderMs, 'f', 2)
            << " | " << QString::number(moveMs, 'f', 2) << " | " << QString::number(profMs, 'f', 2) << "\n";
    }
    out << "(all times in ms; journal mode and synchronous=FULL as configured by the application)\n";
    if (!outPath.isEmpty()) {
        QFile f(outPath);
        if (f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            f.write(report.toUtf8());
        }
    }
    QTextStream(stdout) << report;
    return 0;
}
