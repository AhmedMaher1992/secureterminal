// Shortcut customisation (Phase 8b): the ShortcutMap model, its persisted form in settings.ini, conflict detection,
// refusal of reserved terminal keys, reset, the editor dialog and the terminal view honouring rebound commands.
#include <QClipboard>
#include <QKeySequenceEdit>
#include <QLineEdit>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <QtTest>

#include "app/Settings.h"
#include "terminal/LoopbackTransport.h"
#include "terminal/TerminalSession.h"
#include "ui/ShortcutEditorDialog.h"
#include "ui/ShortcutRegistry.h"
#include "ui/terminal/TerminalView.h"

using namespace st::ui;
using K = QKeySequence;

namespace {
QKeyEvent press(Qt::Key key, Qt::KeyboardModifiers m, QEvent::Type type = QEvent::KeyPress) { return QKeyEvent(type, key, m); }
}  // namespace

class TestShortcuts : public QObject {
    Q_OBJECT
private slots:
    void init() { setActiveShortcuts(ShortcutMap()); }
    void cleanup() { setActiveShortcuts(ShortcutMap()); }

    void defaultsAreValidUniqueAndStablyKeyed() {
        const ShortcutMap map;
        QSet<QString> keys;
        for (const ActionDef& d : actionDefs()) {
            QVERIFY2(QString::fromLatin1(d.key).size() > 3, d.text);
            QVERIFY2(!keys.contains(QString::fromLatin1(d.key)), d.key);
            keys.insert(QString::fromLatin1(d.key));
            QCOMPARE(actionByKey(QString::fromLatin1(d.key)), std::optional<ActionId>(d.id));
            QVERIFY(map.isDefault(d.id));
            for (const K& k : d.keys) {
                const BindProblem p = map.check(d.id, k);
                QVERIFY2(!p, qPrintable(QString::fromLatin1(d.key) + ": " + p.describe(k)));
            }
        }
        QVERIFY(map.overrides().isEmpty());
    }

    void reservedTerminalKeysAreRefused() {
        ShortcutMap map;
        for (const K& k : reservedTerminalKeys()) {
            const BindProblem p = map.setKeys(ActionId::NewTab, {k});
            QVERIFY2(p.kind == BindProblem::Kind::Reserved, qPrintable(k.toString()));
        }
        QVERIFY(map.isDefault(ActionId::NewTab));  // refused changes leave the map untouched
        // Ctrl+W stays legal only as the "close an ended session's tab" default; nobody else may take it.
        QVERIFY(!map.check(ActionId::CloseTabIfEnded, K(Qt::CTRL | Qt::Key_W)));
        QCOMPARE(map.check(ActionId::CloseTab, K(Qt::CTRL | Qt::Key_W)).kind, BindProblem::Kind::Reserved);
    }

    void textProducingAndMultiChordKeysAreRefused() {
        ShortcutMap map;
        QCOMPARE(map.check(ActionId::NewTab, K(Qt::Key_A)).kind, BindProblem::Kind::TypesText);
        QCOMPARE(map.check(ActionId::NewTab, K(Qt::SHIFT | Qt::Key_A)).kind, BindProblem::Kind::TypesText);
        QCOMPARE(map.check(ActionId::NewTab, K(Qt::Key_Return)).kind, BindProblem::Kind::TypesText);
        QCOMPARE(map.check(ActionId::NewTab, K(Qt::CTRL | Qt::ALT | Qt::Key_Q)).kind, BindProblem::Kind::TypesText);  // AltGr+Q = @
        QCOMPARE(map.check(ActionId::NewTab, K(QKeySequence::fromString("Ctrl+K, Ctrl+S"))).kind, BindProblem::Kind::MultiChord);
        QVERIFY(!map.check(ActionId::NewTab, K(Qt::Key_F13)));
        QVERIFY(!map.check(ActionId::NewTab, K(Qt::ALT | Qt::SHIFT | Qt::Key_N)));
    }

    void conflictsAreDetectedAndNameTheOtherAction() {
        ShortcutMap map;
        const BindProblem p = map.setKeys(ActionId::RenameTab, {K(Qt::CTRL | Qt::SHIFT | Qt::Key_T)});
        QCOMPARE(p.kind, BindProblem::Kind::Conflict);
        QCOMPARE(p.other, std::optional<ActionId>(ActionId::NewTab));
        QVERIFY(p.describe(K(Qt::CTRL | Qt::SHIFT | Qt::Key_T)).contains("New Tab"));
        QVERIFY(map.keys(ActionId::RenameTab).isEmpty());
        // Free the key first, then the move succeeds.
        QVERIFY(!map.setKeys(ActionId::NewTab, {K(Qt::CTRL | Qt::ALT | Qt::Key_F1)}));
        QVERIFY(!map.setKeys(ActionId::RenameTab, {K(Qt::CTRL | Qt::SHIFT | Qt::Key_T)}));
        QCOMPARE(map.match(K(Qt::CTRL | Qt::SHIFT | Qt::Key_T), true), std::optional<ActionId>(ActionId::RenameTab));
    }

    void resetRestoresDefaultsAndTakesTheKeyBack() {
        ShortcutMap map;
        QVERIFY(!map.setKeys(ActionId::NewTab, {}));
        QVERIFY(!map.setKeys(ActionId::RenameTab, {K(Qt::CTRL | Qt::SHIFT | Qt::Key_T)}));
        map.reset(ActionId::NewTab);
        QVERIFY(map.isDefault(ActionId::NewTab));
        QVERIFY(map.keys(ActionId::RenameTab).isEmpty());  // no conflict was created by the reset
        map.resetAll();
        QCOMPARE(map, ShortcutMap());
    }

    void overridesPersistThroughSettingsIni() {
        QTemporaryDir dir;
        const QString ini = dir.filePath("settings.ini");
        ShortcutMap map;
        QVERIFY(!map.setKeys(ActionId::ToggleBroadcast, {K(Qt::CTRL | Qt::SHIFT | Qt::Key_B)}));
        QVERIFY(!map.setKeys(ActionId::QuickConnect, {}));  // explicitly unbound
        QVERIFY(!map.setKeys(ActionId::Copy, {K(Qt::CTRL | Qt::ALT | Qt::Key_Insert)}));
        {
            st::app::Settings settings(ini);
            settings.setShortcutOverrides(map.overrides());
            settings.sync();
        }
        st::app::Settings reopened(ini);
        const auto stored = reopened.shortcutOverrides();
        QCOMPARE(stored.size(), 3);
        QCOMPARE(stored.value("broadcast.toggle"), QString("Ctrl+Shift+B"));
        QCOMPARE(stored.value("session.quick-connect"), QString());
        QStringList rejected;
        const ShortcutMap loaded = ShortcutMap::fromOverrides(stored, &rejected);
        QVERIFY2(rejected.isEmpty(), qPrintable(rejected.join("; ")));
        QCOMPARE(loaded, map);
        // Back to defaults clears the section.
        reopened.setShortcutOverrides(ShortcutMap().overrides());
        QVERIFY(reopened.shortcutOverrides().isEmpty());
    }

    void handEditedSettingsCannotBreakTheTerminal() {
        QMap<QString, QString> bad;
        bad.insert("tab.new", "Ctrl+C");             // reserved
        bad.insert("tab.rename", "Ctrl+Shift+R");    // conflicts with Reconnect's default
        bad.insert("no.such.action", "Ctrl+Shift+Y");
        bad.insert("pane.close", "Ctrl+Shift+Nonsense");
        QStringList rejected;
        const ShortcutMap map = ShortcutMap::fromOverrides(bad, &rejected);
        QCOMPARE(rejected.size(), 4);
        QVERIFY(map.isDefault(ActionId::NewTab));
        QVERIFY(map.keys(ActionId::RenameTab).isEmpty());  // its default is "none"
        QVERIFY(map.isDefault(ActionId::ClosePane));
        QVERIFY(!map.match(K(Qt::CTRL | Qt::Key_C), true));
    }

    void swappedBindingsLoadWithoutConflicts() {
        QMap<QString, QString> swap;
        swap.insert("pane.split-horizontal", "Ctrl+Shift+D");
        swap.insert("pane.split-vertical", "Ctrl+Shift+H");
        QStringList rejected;
        const ShortcutMap map = ShortcutMap::fromOverrides(swap, &rejected);
        QVERIFY2(rejected.isEmpty(), qPrintable(rejected.join("; ")));
        QCOMPARE(map.keys(ActionId::SplitHorizontal), QList<K>{K(Qt::CTRL | Qt::SHIFT | Qt::Key_D)});
        QCOMPARE(map.keys(ActionId::SplitVertical), QList<K>{K(Qt::CTRL | Qt::SHIFT | Qt::Key_H)});
    }

    void applicationChordDetectionFollowsTheActiveMap() {
        const auto ev = press(Qt::Key_B, Qt::ControlModifier | Qt::ShiftModifier, QEvent::ShortcutOverride);
        QVERIFY(!isApplicationChord(ev, true));
        ShortcutMap map;
        QVERIFY(!map.setKeys(ActionId::ToggleBroadcast, {K(Qt::CTRL | Qt::SHIFT | Qt::Key_B)}));
        QVERIFY(!map.setKeys(ActionId::NewTab, {}));
        setActiveShortcuts(map);
        QVERIFY(isApplicationChord(ev, true));
        QVERIFY(!isApplicationChord(press(Qt::Key_T, Qt::ControlModifier | Qt::ShiftModifier, QEvent::ShortcutOverride), true));
        // Ctrl+W: terminal while the session lives, application once it ended.
        const auto ctrlW = press(Qt::Key_W, Qt::ControlModifier, QEvent::ShortcutOverride);
        QVERIFY(!isApplicationChord(ctrlW, true));
        QVERIFY(isApplicationChord(ctrlW, false));
    }

    void terminalViewHonoursReboundCopyAndFind() {
        st::terminal::TerminalSession session(st::term::TerminalConfig{40, 5, 100});
        st::terminal::LoopbackTransport loop;
        session.attachTransport(&loop);
        loop.open();
        TerminalView view;
        view.setSession(&session);
        view.resize(400, 200);
        view.show();
        QVERIFY(QTest::qWaitForWindowExposed(&view));
        session.feedNow("hello world");
        view.selectAll();

        ShortcutMap map;
        QVERIFY(!map.setKeys(ActionId::Copy, {K(Qt::CTRL | Qt::ALT | Qt::Key_Insert)}));
        QVERIFY(!map.setKeys(ActionId::Find, {K(Qt::CTRL | Qt::SHIFT | Qt::Key_F)}));
        setActiveShortcuts(map);

        QGuiApplication::clipboard()->setText("before");
        QTest::keyClick(&view, Qt::Key_C, Qt::ControlModifier | Qt::ShiftModifier);  // no longer Copy
        QCOMPARE(QGuiApplication::clipboard()->text(), QString("before"));
        QTest::keyClick(&view, Qt::Key_Insert, Qt::ControlModifier | Qt::AltModifier);
        QVERIFY(QGuiApplication::clipboard()->text().contains("hello world"));

        QTest::keyClick(&view, Qt::Key_F, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY(view.isSearchOpen());

    }

    // Phase 15: 1.1 added defaults (Ctrl+Shift+N for New Window ...). Someone who had given such a key to another command
    // in 1.0 keeps it; the new command starts without one. A clash with a 1.0 default is refused as before.
    void aKeyChosenIn10BeatsANewDefault() {
        const K n(Qt::CTRL | Qt::SHIFT | Qt::Key_N);
        QCOMPARE(ShortcutMap().keys(ActionId::NewWindow), QList<K>{n});
        QStringList rejected;
        const ShortcutMap map = ShortcutMap::fromOverrides({{"tab.rename", "Ctrl+Shift+N"}, {"tab.reopen", "Ctrl+Shift+K; Shift+F11"}}, &rejected);
        QVERIFY2(rejected.isEmpty(), qPrintable(rejected.join("; ")));
        QCOMPARE(map.keys(ActionId::RenameTab), QList<K>{n});
        QVERIFY(map.keys(ActionId::NewWindow).isEmpty() && map.keys(ActionId::CloneTab).isEmpty() && map.keys(ActionId::FullScreen).isEmpty());
        QCOMPARE(map.match(n, true), std::optional(ActionId::RenameTab));
        // Saved again, the user's choice stays (and the new command is stored as explicitly unbound).
        QCOMPARE(ShortcutMap::fromOverrides(map.overrides()), map);
        (void)ShortcutMap::fromOverrides({{"tab.rename", "Ctrl+Shift+T"}}, &rejected);
        QCOMPARE(rejected.size(), 1);
    }

    void editorRefusesReservedAndConflictingKeysAndReturnsValidMap() {
        ShortcutEditorDialog dialog{ShortcutMap()};
        QCOMPARE(dialog.table()->topLevelItemCount(), static_cast<int>(actionDefs().size()));
        dialog.selectAction(ActionId::NewTab);
        QVERIFY(!dialog.assignToSelected(K(Qt::CTRL | Qt::Key_L)));
        QVERIFY(dialog.problemText().contains("reserved"));
        QVERIFY(!dialog.assignToSelected(K(Qt::CTRL | Qt::SHIFT | Qt::Key_R)));
        QVERIFY(dialog.problemText().contains("Reconnect"));
        QVERIFY(dialog.result().isDefault(ActionId::NewTab));
        QVERIFY(dialog.assignToSelected(K(Qt::CTRL | Qt::SHIFT | Qt::Key_J)));
        QVERIFY(dialog.problemText().isEmpty());
        QCOMPARE(dialog.result().keys(ActionId::NewTab), QList<K>{K(Qt::CTRL | Qt::SHIFT | Qt::Key_J)});
        // Typing into the key editor uses the same path.
        dialog.selectAction(ActionId::RenameTab);
        dialog.keyEdit()->setKeySequence(K(Qt::Key_F2));
        emit dialog.keyEdit()->editingFinished();
        QVERIFY(dialog.result().keys(ActionId::RenameTab).isEmpty());  // plain F2 is reserved: refused
        QVERIFY(dialog.problemText().contains("reserved"));
        dialog.keyEdit()->setKeySequence(K(Qt::CTRL | Qt::SHIFT | Qt::Key_F2));
        emit dialog.keyEdit()->editingFinished();
        QCOMPARE(dialog.result().keys(ActionId::RenameTab), QList<K>{K(Qt::CTRL | Qt::SHIFT | Qt::Key_F2)});
        dialog.filterEdit()->setText("rename");
        int visible = 0;
        for (int i = 0; i < dialog.table()->topLevelItemCount(); ++i) visible += dialog.table()->topLevelItem(i)->isHidden() ? 0 : 1;
        QCOMPARE(visible, 1);
        dialog.resetAll();
        QCOMPARE(dialog.result(), ShortcutMap());
    }
};

QTEST_MAIN(TestShortcuts)
#include "test_shortcuts.moc"
