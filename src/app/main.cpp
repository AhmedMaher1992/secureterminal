#include <QApplication>
#include <QDesktopServices>
#include <QDir>
#include <QPushButton>
#include <QUrl>
#include <QCommandLineParser>
#include <QElapsedTimer>
#include <QMessageBox>
#include <QMessageLogContext>
#include <QTimer>
#include <filesystem>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#ifdef _WIN32
#include <windows.h>
#endif

#include "platform/windows/CrashHandler.h"
#include "platform/windows/WindowsCredentialStore.h"
#include "sessions/SessionManager.h"

#include "app/AppPaths.h"
#include "app/Version.h"
#include "app/Settings.h"
#include "common/Logger.h"
#include "platform/ProcessHardening.h"
#include <QStatusBar>
#include <variant>
#include "ssh/SshUri.h"
#include "ui/MainWindow.h"
#ifdef ST_HAVE_SSH
#include "ui/RemoteEditor.h"
#include "ui/UnsavedEdits.h"
#endif

namespace {

#ifdef _WIN32
// securet is a GUI-subsystem program without a console of its own: --version writes to redirected standard output, or
// to the console of the shell that started it.
void printToConsole(const std::string& text) {
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (out == nullptr || out == INVALID_HANDLE_VALUE) {
        if (AttachConsole(ATTACH_PARENT_PROCESS)) {
            out = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        }
    }
    if (out == nullptr || out == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(out, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
}
#else
void printToConsole(const std::string& text) { std::fputs(text.c_str(), stdout); }
#endif

void qtMessageHandler(QtMsgType type, const QMessageLogContext& context, const QString& message) {
    using st::log::Level;
    Level level = Level::Info;
    switch (type) {
        case QtDebugMsg: level = Level::Debug; break;
        case QtInfoMsg: level = Level::Info; break;
        case QtWarningMsg: level = Level::Warning; break;
        case QtCriticalMsg: level = Level::Error; break;
        case QtFatalMsg: level = Level::Critical; break;
    }
    const char* category = context.category ? context.category : "qt";
    st::log::logger().log(level, category, message.toStdString());
    if (type == QtFatalMsg) {
        st::log::logger().stop();
    }
}

}  // namespace

int main(int argc, char* argv[]) {
    st::platform::hardenProcess();

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--version") == 0 || std::strcmp(argv[i], "-v") == 0) {
            printToConsole(std::string("SecureTerminal ") + ST_VERSION_FULL + " (commit " + ST_BUILD_COMMIT + ", Qt " + qVersion() +
                           ", " + ST_COMPILER + ")\n");
            return 0;
        }
    }

    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("SecureTerminal"));
    QApplication::setApplicationName(QStringLiteral("SecureTerminal"));
    QApplication::setApplicationVersion(QStringLiteral(ST_VERSION_FULL));

    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Native terminal and SSH client"));
    parser.addHelpOption();
    parser.addVersionOption();
    const QCommandLineOption smokeTest(QStringLiteral("smoke-test"),
                                       QStringLiteral("Show the main window, then exit."));
    parser.addOption(smokeTest);
    const QCommandLineOption diagnosticsOption(QStringLiteral("diagnostics"),
                                               QStringLiteral("Show the Demo menu and the demo terminal (test data, diagnostics)."));
    parser.addOption(diagnosticsOption);
    const QCommandLineOption crashTestOption(QStringLiteral("crash-test"),
                                             QStringLiteral("Diagnostics only (needs --diagnostics): crash on purpose to test the crash "
                                                            "record. <kind>: access-violation, exception, abort, purecall, worker-access-violation, "
                                                            "stack-overflow, worker-stack-overflow, two-threads."),
                                             QStringLiteral("kind"));
    parser.addOption(crashTestOption);
    const QCommandLineOption demoOption(QStringLiteral("demo"),
                                        QStringLiteral("Feed a named demo into the terminal at startup."),
                                        QStringLiteral("name"));
    const QCommandLineOption grabOption(QStringLiteral("grab"),
                                        QStringLiteral("Save a screenshot of the window to <file> and exit."),
                                        QStringLiteral("file"));
    const QCommandLineOption grabDelayOption(QStringLiteral("grab-delay"),
                                             QStringLiteral("Milliseconds to wait before the screenshot (default 1500)."),
                                             QStringLiteral("ms"), QStringLiteral("1500"));
    const QCommandLineOption largeOutputOption(QStringLiteral("large-output"),
                                               QStringLiteral("Generate <lines> lines of output asynchronously at startup."),
                                               QStringLiteral("lines"));
    parser.addOption(demoOption);
    parser.addOption(grabOption);
    parser.addOption(grabDelayOption);
    parser.addOption(largeOutputOption);
    const QCommandLineOption shellOption(QStringList{QStringLiteral("shell")},
                                         QStringLiteral("Shell for the first tab: cmd, powershell, pwsh or a path (default: best installed)."),
                                         QStringLiteral("shell"));
    const QCommandLineOption cwdOption(QStringLiteral("cwd"), QStringLiteral("Working directory for the first shell."),
                                       QStringLiteral("dir"));
    const QCommandLineOption loopbackOption(QStringLiteral("loopback"),
                                            QStringLiteral("Open the loopback demo terminal instead of a shell."));
    const QCommandLineOption sendOption(QStringLiteral("send"),
                                        QStringLiteral("Type <text> into the first terminal (escapes: \\r \\e \\xHH). Repeatable."),
                                        QStringLiteral("text"));
    const QCommandLineOption sendDelayOption(QStringLiteral("send-delay"),
                                             QStringLiteral("Milliseconds before the first --send (default 1500)."),
                                             QStringLiteral("ms"), QStringLiteral("1500"));
    const QCommandLineOption sendIntervalOption(QStringLiteral("send-interval"),
                                                QStringLiteral("Milliseconds between --send values (default 800)."),
                                                QStringLiteral("ms"), QStringLiteral("800"));
    const QCommandLineOption sshKeyOption(QStringLiteral("ssh-key"),
                                          QStringLiteral("Private key file for the ssh:// connection (default: agent, keyboard-interactive, password)."),
                                          QStringLiteral("file"));
    const QCommandLineOption sshRecordOption(QStringLiteral("ssh-record"),
                                             QStringLiteral("DIAGNOSTICS: write the raw bytes received from the server to <file> (never keystrokes or passwords)."),
                                             QStringLiteral("file"));
    parser.addPositionalArgument(QStringLiteral("uri"), QStringLiteral("ssh://[user@]host[:port] to connect to."), QStringLiteral("[uri]"));
    parser.addOption(sshKeyOption);
    const QCommandLineOption sessionOption(QStringLiteral("session"),
                                           QStringLiteral("Open the saved session with this name or id."),
                                           QStringLiteral("name|id"));
    parser.addOption(sessionOption);
    const QCommandLineOption splitOption(QStringLiteral("split"),
                                         QStringLiteral("After startup split the first tab: h = new pane below, v = new pane to the right (e.g. hv)."),
                                         QStringLiteral("sequence"));
    const QCommandLineOption tabsOption(QStringLiteral("tabs"), QStringLiteral("Open <n> additional local terminals at startup."),
                                        QStringLiteral("n"));
    parser.addOption(splitOption);
    parser.addOption(tabsOption);
    parser.addOption(sshRecordOption);
    parser.addOption(shellOption);
    parser.addOption(cwdOption);
    parser.addOption(loopbackOption);
    parser.addOption(sendOption);
    parser.addOption(sendDelayOption);
    parser.addOption(sendIntervalOption);
    parser.process(app);

    const auto paths = st::app::AppPaths::resolve();
    const bool pathsOk = paths.ensureExists();

    st::app::Settings settings(paths.settingsFile());

    st::log::LoggerOptions logOptions;
    logOptions.file = paths.logFile().toStdString();
    logOptions.level = settings.logLevel();
    const QByteArray envLevel = qgetenv("SECURETERMINAL_LOG_LEVEL");
    if (const auto parsed = st::log::parseLevel(envLevel.toStdString())) {
        logOptions.level = *parsed;
    }
    if (!st::log::logger().start(std::move(logOptions))) {
        qWarning("Unable to open log file %s", qPrintable(paths.logFile()));
    }
    qInstallMessageHandler(qtMessageHandler);

#ifdef _WIN32
    // Phase 12: a crash writes a minidump and a short text record into the log folder (local only; nothing is sent).
    const std::wstring crashDir = QDir::toNativeSeparators(paths.logDir).toStdWString();
    if (st::platform::win::installCrashHandler({crashDir, ST_VERSION_FULL, ST_BUILD_COMMIT})) {
        ST_INFO("app", "crash records go to the log folder");
        // Phase 13: only the newest 10 record pairs are kept.
        if (const int pruned = st::platform::win::pruneCrashRecords(crashDir, 10); pruned > 0) {
            ST_INFO("app", "removed {} file(s) of older crash records (the newest 10 are kept)", pruned);
        }
    } else {
        ST_WARN("app", "crash records are not available (dbghelp.dll or the helper thread could not be set up)");
    }
#endif

    ST_INFO("app", "SecureTerminal {} (commit {}) starting (Qt {})", ST_VERSION_FULL, ST_BUILD_COMMIT, qVersion());
#ifdef ST_HAVE_SSH
    // Phase 12: private folders of remotely edited files that an earlier run did not remove (it crashed or was killed).
    if (const int stale = st::ui::RemoteEditManager::removeStaleFolders(); stale > 0) {
        ST_INFO("app", "removed {} folder(s) of edited remote files left by an earlier run", stale);
    }
#endif
    if (!pathsOk) {
        ST_WARN("app", "Could not create all application directories under {}",
                paths.configDir.toStdString());
    }

    std::unique_ptr<st::sessions::SessionManager> sessionManager;
    {
        QElapsedTimer openTimer;
        openTimer.start();
        auto opened = st::sessions::SessionManager::open(std::filesystem::path(paths.dataDir.toStdWString()) / L"sessions.db",
                                                         std::make_shared<st::platform::win::WindowsCredentialStore>());
        if (opened.ok()) {
            sessionManager = std::move(opened).value();
            ST_INFO("app", "session database opened in {} ms", openTimer.elapsed());
            if (auto report = sessionManager->reconcileCredentials(); report.ok()) {
                ST_INFO("app", "credential reconciliation: {} records, {} secrets removed",
                        report.value().orphanRecordsRemoved, report.value().orphanSecretsRemoved);
            }
        } else {
            // The database is never deleted or replaced automatically; the application continues without saved sessions.
            ST_ERROR("app", "session database unavailable: {}", opened.error().message);
            if (!parser.isSet(smokeTest) && !parser.isSet(grabOption)) {
                QMessageBox::warning(nullptr, QStringLiteral("SecureTerminal"),
                                     QStringLiteral("Saved sessions are unavailable:\n\n%1\n\nThe database file was left untouched. "
                                                    "Quick Connect and local shells still work.")
                                         .arg(QString::fromStdString(opened.error().message)));
            }
        }
    }

    auto window = std::make_unique<st::ui::MainWindow>(settings);
    window->setSessionManager(sessionManager.get());
    window->setDiagnosticsVisible(parser.isSet(diagnosticsOption));
    window->show();

    // The first tab: a local shell unless a demo-style run (or --loopback) asks otherwise.
    window->setDataDirectory(paths.dataDir);
    const QStringList positional = parser.positionalArguments();
    bool opened = false;
    if (parser.isSet(sessionOption)) {
        if (sessionManager == nullptr) {
            window->statusBar()->showMessage(QStringLiteral("--session: saved sessions are unavailable."), 15000);
        } else if (auto found = sessionManager->findSessions(parser.value(sessionOption).toStdString()); !found.ok()) {
            window->statusBar()->showMessage(QString::fromStdString(found.error().message), 15000);
        } else if (found.value().size() != 1) {
            window->statusBar()->showMessage(QStringLiteral("--session: %1 sessions match '%2'.")
                                                 .arg(found.value().size()).arg(parser.value(sessionOption)), 15000);
        } else {
            opened = window->openSavedSession(QString::fromStdString(found.value().front().id));
        }
    }
    if (!opened && !positional.isEmpty()) {
        // ssh://user@host:port. The URI cannot carry commands or passwords (see ssh/SshUri.h).
        const auto parsed = st::ssh::parseSshUri(positional.first().toUtf8().toStdString());
        if (const auto* uri = std::get_if<st::ssh::SshUri>(&parsed)) {
            if (uri->username) {
                st::ssh::SshSessionConfig config;
                config.host = uri->host;
                config.port = uri->port;
                config.username = *uri->username;
                if (parser.isSet(sshKeyOption)) {
                    config.authMethods = {{st::ssh::AuthMethodKind::PublicKey, parser.value(sshKeyOption).toStdString()}};
                }
                config.recordOutputPath = parser.value(sshRecordOption).toStdString();
                opened = window->openSsh(config);
            } else {
                window->quickConnect(positional.first());  // no user name: let the user complete the form
                opened = window->tabCount() > 0;
            }
        } else {
            const QString why = QString::fromStdString(std::get<st::ssh::SshUriError>(parsed).message);
            ST_WARN("app", "invalid ssh URI: {}", why.toStdString());
            window->statusBar()->showMessage(QStringLiteral("Invalid ssh URI: %1").arg(why), 15000);
        }
    }
    const bool wantLoopback = parser.isSet(loopbackOption) || (parser.isSet(smokeTest) && !parser.isSet(shellOption));
    bool startLocal = true;
    bool restore = false;
    if (sessionManager != nullptr && !parser.isSet(shellOption) && !wantLoopback) {
        if (auto s = sessionManager->applicationSettings(); s.ok()) {
            startLocal = s.value().openLocalShellAtStartup;
            restore = s.value().restoreWorkspaceAtStartup;
        }
    }
    if (!opened && restore) {
        const auto report = window->restoreWorkspace();  // an explicit --session / ssh:// launch wins over restoring
        opened = !report.skipped;                         // nothing restorable: fall through to the normal start
    }
    // Phase 15: auto sessions, unless the command line said what to open. They come next to a restored workspace; the
    // local terminal below opens only when nothing else did.
    const bool explicitLaunch = parser.isSet(sessionOption) || !positional.isEmpty() || parser.isSet(shellOption) || wantLoopback;
    if (sessionManager != nullptr && !explicitLaunch) {
        const auto report = window->openAutoSessions();
        opened = opened || report.sessions > 0 || report.snapshot;
    }
    if (!opened && !startLocal) {
        opened = true;  // startup behaviour "no tab": the user opens one from the session browser
    }
    if (!opened) {
        // Phase 13: a shell that cannot be started leaves its tab with the error and a choice of other shells; the loopback
        // demo opens only when asked for (--loopback, or --smoke-test without --shell).
        if (wantLoopback) window->openLoopbackDemo();
        else window->openFirstLocalShell(parser.value(shellOption), parser.value(cwdOption));
    }

    if (parser.isSet(splitOption)) {
        for (const QChar ch : parser.value(splitOption)) {
            if (auto* a = window->action(ch == QLatin1Char('h') ? st::ui::ActionId::SplitHorizontal : st::ui::ActionId::SplitVertical)) {
                a->trigger();
            }
        }
    }
    for (int i = 0, n = parser.value(tabsOption).toInt(); i < n; ++i) {
        window->openLocalShell(parser.value(shellOption), parser.value(cwdOption));
    }

    if (parser.isSet(demoOption)) {
        for (const QString& name : parser.value(demoOption).split(QLatin1Char(','), Qt::SkipEmptyParts)) {
            window->runDemo(name);
        }
    }
    if (parser.isSet(largeOutputOption)) {
        window->startLargeOutput(parser.value(largeOutputOption).toInt());
    }
    if (parser.isSet(sendOption)) {
        const QStringList texts = parser.values(sendOption);
        const int interval = parser.value(sendIntervalOption).toInt();
        int when = parser.value(sendDelayOption).toInt();
        for (const QString& text : texts) {
            QTimer::singleShot(when, &app, [&window, text] {
                if (window) {
                    window->sendText(text);
                }
            });
            when += interval;
        }
    }
    if (parser.isSet(grabOption)) {
        const QString file = parser.value(grabOption);
        QTimer::singleShot(parser.value(grabDelayOption).toInt(), &app, [&app, &window, file] {
            const bool ok = window->grab().save(file);
            ST_INFO("app", "screenshot {} {}", file.toStdString(), ok ? "saved" : "FAILED");
            app.exit(ok ? 0 : 3);
        });
    }
#ifdef _WIN32
    // A crash record newer than the last one reported: say where it is (once).
    if (const auto records = st::platform::win::crashRecords(crashDir); !records.empty()) {
        const QString newest = QString::fromStdWString(records.back());
        if (newest > settings.lastCrashRecordSeen()) {
            settings.setLastCrashRecordSeen(newest);
            const QString folder = QDir::toNativeSeparators(paths.logDir);
            ST_WARN("app", "the previous run ended with a crash; its record is {} in the log folder", newest.toStdString());
            if (!parser.isSet(smokeTest) && !parser.isSet(grabOption)) {
                auto* box = new QMessageBox(QMessageBox::Warning, QStringLiteral("SecureTerminal"),
                                            QStringLiteral("SecureTerminal ended unexpectedly the last time it ran.\n\n"
                                                           "A crash record was saved on this computer; nothing was sent anywhere:\n%1\\%2\n"
                                                           "and the minidump next to it (.dmp).\n\nThe text record contains no terminal content "
                                                           "and no secrets. The minidump holds thread stacks, which can contain fragments of "
                                                           "what the program was processing: look at it before you share it.")
                                                .arg(folder, newest),
                                            QMessageBox::Close, window.get());
                box->setAttribute(Qt::WA_DeleteOnClose);
                QPushButton* open = box->addButton(QStringLiteral("Open Folder"), QMessageBox::ActionRole);
                QObject::connect(open, &QPushButton::clicked, box, [folder] { QDesktopServices::openUrl(QUrl::fromLocalFile(folder)); });
                box->open();  // not modal for the application: the window stays usable
            }
        }
    }
    if (!parser.isSet(smokeTest) && !parser.isSet(grabOption)) (void)window->offerScratchpadRecovery();
#ifdef ST_HAVE_SSH
    // Phase 13: edited remote files whose changes an earlier run did not upload (it crashed, was killed, or closed
    // without being able to ask) were kept by removeStaleFolders() above; offer them (not modal for the application).
    if (!parser.isSet(smokeTest) && !parser.isSet(grabOption)) {
        if (const auto recovered = st::ui::RemoteEditManager::recoverableEdits(); !recovered.isEmpty()) {
            ST_WARN("app", "{} edited remote file(s) from an earlier run were not uploaded; offering them", recovered.size());
            (void)st::ui::offerRecoveredEdits(window.get(), recovered);
        }
    }
#endif
    if (parser.isSet(crashTestOption)) {
        const QString kind = parser.value(crashTestOption);
        if (!parser.isSet(diagnosticsOption)) {
            ST_WARN("app", "--crash-test is ignored without --diagnostics");
        } else {
            using st::platform::win::CrashKind;
            const CrashKind k = kind == QLatin1String("exception")                 ? CrashKind::CppException
                                : kind == QLatin1String("abort")                   ? CrashKind::Abort
                                : kind == QLatin1String("purecall")                ? CrashKind::PureCall
                                : kind == QLatin1String("worker-access-violation") ? CrashKind::WorkerAccessViolation
                                : kind == QLatin1String("stack-overflow")          ? CrashKind::StackOverflow
                                : kind == QLatin1String("worker-stack-overflow")   ? CrashKind::WorkerStackOverflow
                                : kind == QLatin1String("two-threads")             ? CrashKind::TwoThreads
                                                                                   : CrashKind::AccessViolation;
            ST_WARN("app", "--crash-test {}: crashing on purpose", kind.toStdString());
            st::log::logger().stop();  // the log is complete before the crash
            QTimer::singleShot(200, &app, [k] { st::platform::win::crashForTesting(k); });
        }
    }
#endif
    if (parser.isSet(smokeTest) && !(parser.isSet(crashTestOption) && parser.isSet(diagnosticsOption))) {
        QTimer::singleShot(0, &app, &QApplication::quit);
    }
    const int rc = QApplication::exec();

    window.reset();
    ST_INFO("app", "Exiting with code {}", rc);
    qInstallMessageHandler(nullptr);
    st::log::logger().stop();
    return rc;
}
