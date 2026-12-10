// Phase 11 part 3: Tools > Options, Help > About and the settings that moved out of the Windows registry.
// The Options dialog shows the stored values, refuses invalid ones (OK/Apply disabled, the reason shown), stores the
// settings.ini part in settings.ini and the rest in the session database, applies everything to the running window
// without a restart, and "Restore Defaults" brings back the defaults. About lists the versions and folders.
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QToolBar>
#include <QtTest>

#include "app/Options.h"
#include "app/Settings.h"
#include "app/Version.h"
#include "security/InMemoryCredentialStore.h"
#include "sessions/SessionManager.h"
#include "ui/AboutDialog.h"
#include "ui/ButtonBar.h"
#include "ui/MainWindow.h"
#include "ui/OptionsDialog.h"
#include "ui/Preferences.h"
#include "ui/WorkspaceController.h"

using namespace st::ui;
using st::sessions::SessionManager;

class OptionsUiTest : public QObject {
    Q_OBJECT

    QTemporaryDir m_dir;
    std::unique_ptr<SessionManager> m_manager;

private slots:
    void init() {
        auto opened = SessionManager::open(std::filesystem::path(m_dir.path().toStdWString()) / L"options.db",
                                           std::make_shared<st::security::InMemoryCredentialStore>());
        QVERIFY(opened.ok());
        m_manager = std::move(opened).value();
    }
    void cleanup() { m_manager.reset(); }

    void validationNamesEveryProblem() {
        st::app::UiOptions o;
        QVERIFY(st::app::validate(o).isEmpty());
        o.downloadFolder = QStringLiteral("relative\\folder");
        o.terminalLogFolder = m_dir.filePath(QStringLiteral("does-not-exist"));
        const QStringList problems = st::app::validate(o);
        QCOMPARE(problems.size(), 2);
        QVERIFY(problems.at(0).contains("full path"));
        QVERIFY(problems.at(1).contains("does not exist"));
        o.downloadFolder = m_dir.path();
        o.terminalLogFolder = m_dir.path();
        QVERIFY(st::app::validate(o).isEmpty());
    }

    // settings.ini round trip, including values that were stored in the Windows registry before Phase 11.
    void settingsLiveInTheIniFile() {
        const QString ini = m_dir.filePath(QStringLiteral("round.ini"));
        {
            st::app::Settings s(ini);
            QCOMPARE(s.uiOptions(), st::app::UiOptions{});  // defaults
            st::app::UiOptions o;
            o.zmodemAutoDetect = false;
            o.downloadFolder = m_dir.path();
            o.buttonBarVisible = false;
            o.terminalLogFolder = m_dir.path();
            o.logLevel = st::log::Level::Debug;
            o.confirmMultilinePaste = false;
            o.warnBeforeBroadcast = false;
            s.setUiOptions(o);
            s.sync();
        }
        st::app::Settings again(ini);
        const auto o = again.uiOptions();
        QVERIFY(!o.zmodemAutoDetect && !o.buttonBarVisible && !o.confirmMultilinePaste && !o.warnBeforeBroadcast);
        QCOMPARE(o.downloadFolder, m_dir.path());
        QVERIFY(o.logLevel == st::log::Level::Debug);  // QCOMPARE would pick st::log::toString
        QSettings raw(ini, QSettings::IniFormat);
        QCOMPARE(raw.value("transfers/zmodemAutoDetect").toBool(), false);
        QCOMPARE(raw.value("confirmations/multilinePaste").toBool(), false);
    }

    void theDialogValidatesStoresAndApplies() {
        st::app::Settings settings(m_dir.filePath(QStringLiteral("dialog.ini")));
        MainWindow w(settings);
        w.setSessionManager(m_manager.get());
        OptionsDialog d(settings.uiOptions(), m_manager.get(), &w);
        QVERIFY(d.problems().isEmpty());
        QVERIFY(d.buttons()->button(QDialogButtonBox::Ok)->isEnabled());
        // An invalid folder: OK and Apply are disabled and the reason is shown.
        d.downloadEdit()->setText(QStringLiteral("not\\absolute"));
        QVERIFY(!d.buttons()->button(QDialogButtonBox::Ok)->isEnabled());
        QVERIFY(!d.buttons()->button(QDialogButtonBox::Apply)->isEnabled());
        QVERIFY(d.problemLabel()->text().contains("full path"));
        QVERIFY(!d.apply());
        // Valid values are stored and applied to the running window at once.
        connect(&d, &OptionsDialog::applied, &w, &MainWindow::applyOptions);
        d.downloadEdit()->setText(m_dir.path());
        d.zmodemCheck()->setChecked(false);
        d.buttonBarCheck()->setChecked(false);
        d.pasteCheck()->setChecked(false);
        d.logLevelBox()->setCurrentIndex(d.logLevelBox()->findText(QStringLiteral("Warning")));
        d.startupBox()->setCurrentIndex(2);  // restore previous workspace
        d.shellBox()->setCurrentIndex(d.shellBox()->findData(static_cast<int>(st::sessions::LocalShellKind::Cmd)));
        QVERIFY2(d.apply(), qPrintable(d.errorText()));
        QVERIFY(!w.controller().transferAutoDetect());
        QVERIFY(!w.buttonBar()->isVisibleTo(&w));
        QVERIFY(!Preferences::instance().confirmMultilinePaste());
        QCOMPARE(Preferences::instance().downloadFolder(), m_dir.path());
        QVERIFY(st::log::logger().level() == st::log::Level::Warning);  // QCOMPARE would pick st::log::toString
        const auto stored = settings.uiOptions();
        QVERIFY(!stored.zmodemAutoDetect && !stored.buttonBarVisible && !stored.confirmMultilinePaste);
        const auto app = m_manager->applicationSettings().value();
        QVERIFY(app.restoreWorkspaceAtStartup);
        QCOMPARE(app.defaultLocalShell, st::sessions::LocalShellKind::Cmd);
        // Restore Defaults fills in the defaults; applying them brings everything back.
        d.buttons()->button(QDialogButtonBox::RestoreDefaults)->click();
        QCOMPARE(d.values().ui, st::app::UiOptions{});
        QVERIFY(d.apply());
        QVERIFY(w.controller().transferAutoDetect());
        QVERIFY(w.buttonBar()->isVisibleTo(&w) || !w.isVisible());
        QVERIFY(Preferences::instance().confirmMultilinePaste());
        QCOMPARE(settings.uiOptions(), st::app::UiOptions{});
        QCOMPARE(m_manager->applicationSettings().value(), st::sessions::ApplicationSettings{});
        QVERIFY(st::log::logger().level() == st::log::Level::Info);  // QCOMPARE would pick st::log::toString
    }

    // The menu toggles and the Options dialog are views of the same stored values.
    void menuTogglesStoreTheSameSettings() {
        st::app::Settings settings(m_dir.filePath(QStringLiteral("toggles.ini")));
        MainWindow w(settings);
        w.setSessionManager(m_manager.get());  // the button bar comes with the session manager
        QVERIFY(w.buttonBar() != nullptr);
        w.action(ActionId::ToggleButtonBar)->trigger();
        QCOMPARE(settings.uiOptions().buttonBarVisible, w.buttonBar()->isVisibleTo(&w));
        w.zmodemAutoDetectAction()->trigger();
        QCOMPARE(settings.uiOptions().zmodemAutoDetect, w.controller().transferAutoDetect());
    }

    void aboutListsVersionsAndFolders() {
        QStringList names;
        QString all;
        for (const auto& [name, value] : AboutDialog::facts()) {
            names << name;
            all += value + QLatin1Char('\n');
        }
        for (const char* n : {"Version", "Build", "Qt", "libssh", "SQLite", "Data folder", "Settings", "Log folder"}) {
            QVERIFY2(names.contains(QString::fromLatin1(n)), n);
        }
        QVERIFY(all.contains(QStringLiteral(ST_VERSION_FULL)));
        QVERIFY(all.contains(QString::fromLatin1(qVersion())));
#ifdef ST_HAVE_SSH
        QVERIFY(all.contains(QStringLiteral("0.11")));
        QVERIFY(names.contains(QStringLiteral("mbedTLS")));
#endif
        // The notices are found next to the executable (as installed): put a copy next to this test executable.
        const QString target = QCoreApplication::applicationDirPath() + QStringLiteral("/THIRD-PARTY-NOTICES.txt");
        QFile::remove(target);
        QVERIFY(QFile::copy(QStringLiteral(ST_TEST_NOTICES), target));
        QCOMPARE(AboutDialog::noticesPath(), target);
        AboutDialog about;
        QVERIFY(about.noticesButton()->isEnabled());
    }
};

QTEST_MAIN(OptionsUiTest)
#include "test_options_ui.moc"
