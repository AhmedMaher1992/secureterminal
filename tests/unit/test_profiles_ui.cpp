// Phase 8b profiles in the UI: colour schemes and custom palettes, the cursor default reaching the engine, bell modes
// (rate limited), automatic logging on connect, and the Profiles dialog round-tripping every setting.
#include <QCheckBox>
#include <QComboBox>
#include <QLineEdit>
#include <QMessageBox>
#include <QTimer>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>
#include <filesystem>

#include "security/InMemoryCredentialStore.h"
#include "sessions/SessionManager.h"
#include "terminal/TerminalSession.h"
#include "ui/ActiveTerminal.h"
#include "ui/ProfilesDialog.h"
#include "ui/terminal/TerminalView.h"

using namespace st::sessions;
using st::ui::ActiveTerminal;
using st::ui::TerminalPalette;
using st::ui::TerminalView;

class TestProfilesUi : public QObject {
    Q_OBJECT
private slots:
    void everySchemeHasItsOwnColours() {
        QSet<QRgb> backgrounds;
        for (ColorScheme s : {ColorScheme::Dark, ColorScheme::Light, ColorScheme::SolarizedDark, ColorScheme::SolarizedLight,
                              ColorScheme::HighContrast}) {
            TerminalProfile p;
            p.colorScheme = s;
            backgrounds.insert(st::ui::paletteFor(p).background);
        }
        QCOMPARE(backgrounds.size(), 5);
        TerminalProfile solarized;
        solarized.colorScheme = ColorScheme::SolarizedDark;
        QCOMPARE(st::ui::paletteFor(solarized).background & 0xFFFFFFu, 0x002B36u);
        QCOMPARE(st::ui::paletteFor(solarized).indexed[1] & 0xFFFFFFu, 0xDC322Fu);  // Solarized red as ANSI 1
    }

    void customPaletteDrivesTheView() {
        CustomPalette colors{};
        for (std::size_t i = 0; i < colors.size(); ++i) colors[i] = static_cast<std::uint32_t>(0x100000 + i);
        TerminalProfile p;
        p.colorScheme = ColorScheme::Custom;
        p.customPalette = formatCustomPalette(colors);
        const TerminalPalette pal = st::ui::paletteFor(p);
        QCOMPARE(pal.foreground & 0xFFFFFFu, 0x100000u);
        QCOMPARE(pal.background & 0xFFFFFFu, 0x100001u);
        QCOMPARE(pal.indexed[15] & 0xFFFFFFu, 0x100013u);
        QCOMPARE(pal.customColors(), colors);
        p.customPalette = "garbage";
        QCOMPARE(st::ui::paletteFor(p).background, TerminalPalette::dark().background);  // never an unreadable screen
    }

    void cursorAndBellSettingsReachEngineAndView() {
        TerminalProfile p;
        p.cursorShape = CursorShape::Bar;
        p.cursorBlink = false;
        p.bell = BellMode::Visual;
        ActiveTerminal t(1, p);
        QVERIFY(t.session()->terminal().cursor().shape == st::term::CursorShape::Bar);
        QVERIFY(!t.session()->terminal().cursor().blinking);
        t.session()->feedNow("\x1b[5 q\x1b[0 q");  // a program sets a style, then asks for the default back
        QVERIFY(t.session()->terminal().cursor().shape == st::term::CursorShape::Bar);
        QCOMPARE(t.view()->bellMode(), TerminalView::BellMode::Visual);

        t.session()->feedNow("\a");
        QCOMPARE(t.view()->bellsRung(), 1);
        QVERIFY(t.view()->isFlashing());
        t.session()->feedNow("\a\a\a\a\a\a\a\a");  // a BEL storm right after the first bell: suppressed
        QCOMPARE(t.view()->bellsRung(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(!t.view()->isFlashing(), 2000);  // the flash is short
        QTest::qWait(250);                                         // the 200 ms window has passed
        t.session()->feedNow("\a");
        QCOMPARE(t.view()->bellsRung(), 2);

        TerminalProfile quiet;
        quiet.bell = BellMode::None;
        ActiveTerminal q(2, quiet);
        q.session()->feedNow("\a");
        QCOMPARE(q.view()->bellsRung(), 0);
        QVERIFY(!q.view()->isFlashing());
    }

    void automaticLoggingStartsOnConnectWithTheTemplate() {
        QTemporaryDir dir;
        TerminalProfile p;
        p.logAutoStart = true;
        p.logFormat = LogFormat::PlainText;
        p.logDirectory = dir.path().toStdString();
        p.logFileTemplate = "%S-%H.log";
        ActiveTerminal t(3, p);
        t.setLogSessionName("ops box");
        QSignalSpy started(&t, &ActiveTerminal::loggingStarted);
        t.startLoopback();  // reaches Running immediately
        QCOMPARE(started.count(), 1);
        const QString path = started.at(0).at(0).toString();
        QCOMPARE(QFileInfo(path).fileName(), QString("ops_box-loopback.log"));
        QCOMPARE(QFileInfo(path).absolutePath(), QFileInfo(dir.path()).absoluteFilePath());
        QVERIFY(t.session()->recordingFormat() == st::terminal::TerminalSession::RecordingOptions::Format::PlainText);
        t.session()->feedNow("\x1b[32mlogged line\x1b[0m\r\n");
        t.session()->stopRecording();
        QTRY_VERIFY(t.session()->recordingState() == st::terminal::TerminalRecorder::State::Stopped);
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), QByteArray("logged line\n"));

        // A second terminal with the same template gets its own file.
        ActiveTerminal second(4, p);
        second.setLogSessionName("ops box");
        QSignalSpy started2(&second, &ActiveTerminal::loggingStarted);
        second.startLoopback();
        QCOMPARE(QFileInfo(started2.at(0).at(0).toString()).fileName(), QString("ops_box-loopback-2.log"));
        second.session()->stopRecording();

        // Not enabled: nothing starts.
        ActiveTerminal off(5, TerminalProfile{});
        QSignalSpy none(&off, &ActiveTerminal::loggingStarted);
        off.startLoopback();
        QCOMPARE(none.count(), 0);
        QVERIFY(off.session()->recordingState() == st::terminal::TerminalRecorder::State::Stopped);
    }

    void profilesDialogRoundTripsTheNewSettings() {
        QTemporaryDir dir;
        auto opened = SessionManager::open(std::filesystem::path(dir.filePath("p.db").toStdWString()),
                                           std::make_shared<st::security::InMemoryCredentialStore>());
        QVERIFY(opened.ok());
        auto manager = std::move(opened).value();
        st::ui::ProfilesDialog dialog(*manager);
        dialog.selectProfile(kDefaultProfileId);
        const TerminalProfile before = manager->getProfile(kDefaultProfileId).value();
        QCOMPARE(dialog.editedProfile().logFileTemplate, before.logFileTemplate);  // nothing changes by merely opening it

        auto* scheme = dialog.findChild<QComboBox*>("scheme");
        auto* shape = dialog.findChild<QComboBox*>("cursorShape");
        auto* blink = dialog.findChild<QCheckBox*>("cursorBlink");
        auto* bell = dialog.findChild<QComboBox*>("bell");
        auto* term = dialog.findChild<QComboBox*>("terminalType");
        auto* format = dialog.findChild<QComboBox*>("logFormat");
        auto* stamps = dialog.findChild<QCheckBox*>("logTimestamps");
        auto* tmpl = dialog.findChild<QLineEdit*>("logTemplate");
        QVERIFY(scheme && shape && blink && bell && term && format && stamps && tmpl);
        scheme->setCurrentIndex(scheme->findData(static_cast<int>(ColorScheme::Custom)));
        shape->setCurrentIndex(shape->findData(static_cast<int>(CursorShape::Underline)));
        blink->setChecked(false);
        bell->setCurrentIndex(bell->findData(static_cast<int>(BellMode::None)));
        term->setCurrentIndex(term->findData(QString("vt100")));
        format->setCurrentIndex(format->findData(static_cast<int>(LogFormat::PlainText)));
        QVERIFY(stamps->isEnabled());
        stamps->setChecked(true);
        tmpl->setText("%H.log");
        QVERIFY(dialog.save());

        const TerminalProfile after = manager->getProfile(kDefaultProfileId).value();
        QVERIFY(after.colorScheme == ColorScheme::Custom);
        // Switching to Custom starts from the colours that were shown (the Dark scheme here).
        QCOMPARE(parseCustomPalette(after.customPalette).value(), TerminalPalette::dark().customColors());
        QVERIFY(after.cursorShape == CursorShape::Underline);
        QVERIFY(!after.cursorBlink);
        QVERIFY(after.bell == BellMode::None);
        QCOMPARE(QString::fromStdString(after.terminalType), QString("vt100"));
        QVERIFY(after.logFormat == LogFormat::PlainText);
        QVERIFY(after.logTimestamps);
        QCOMPARE(QString::fromStdString(after.logFileTemplate), QString("%H.log"));

        tmpl->setText("bad/name.log");  // refused by validation, the stored profile is unchanged
        QTimer::singleShot(0, [] {
            for (QWidget* w : QApplication::topLevelWidgets()) {
                if (auto* box = qobject_cast<QMessageBox*>(w)) box->accept();
            }
        });
        QVERIFY(!dialog.save());
        QCOMPARE(QString::fromStdString(manager->getProfile(kDefaultProfileId).value().logFileTemplate), QString("%H.log"));
    }

    // Phase 9: highlighting rules and the links switch are edited, validated and stored per profile.
    void highlightRulesAndLinksRoundTrip() {
        QTemporaryDir dir;
        auto opened = SessionManager::open(std::filesystem::path(dir.filePath("h.db").toStdWString()),
                                           std::make_shared<st::security::InMemoryCredentialStore>());
        QVERIFY(opened.ok());
        auto manager = std::move(opened).value();
        st::ui::ProfilesDialog dialog(*manager);
        dialog.selectProfile(kDefaultProfileId);
        QVERIFY(dialog.linksCheck()->isChecked());  // links are on by default
        st::sessions::HighlightRule r;
        r.pattern = R"(\berror\b)";
        r.regex = true;
        r.color = 0x12AB34;
        r.bold = true;
        dialog.addHighlightRow(r);
        dialog.linksCheck()->setChecked(false);
        QVERIFY(dialog.save());
        const TerminalProfile after = manager->getProfile(kDefaultProfileId).value();
        QVERIFY(!after.linksEnabled);
        QCOMPARE(after.highlights.size(), std::size_t(1));
        QCOMPARE(after.highlights[0], r);

        st::sessions::HighlightRule slow;
        slow.pattern = "(a+)+$";
        slow.regex = true;
        dialog.addHighlightRow(slow);
        QTimer::singleShot(0, [] {
            for (QWidget* w : QApplication::topLevelWidgets()) {
                if (auto* box = qobject_cast<QMessageBox*>(w)) box->accept();
            }
        });
        QVERIFY(!dialog.save());  // rejected: too slow
        QCOMPARE(manager->getProfile(kDefaultProfileId).value().highlights.size(), std::size_t(1));
    }
};

QTEST_MAIN(TestProfilesUi)
#include "test_profiles_ui.moc"
