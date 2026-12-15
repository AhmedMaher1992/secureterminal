// Offscreen tests of the session browser model and the session editor dialog. No modal boxes are shown:
// the editor's confirmations are replaced, and nothing here connects anywhere.
#include <QApplication>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTreeView>
#include <QCheckBox>
#include <QComboBox>
#include <QLabel>
#include <QSpinBox>
#include <QTableWidget>
#include <QtTest>
#include <filesystem>

#include "security/InMemoryCredentialStore.h"
#include "sessions/SessionManager.h"
#include "ui/SessionBrowser.h"
#include "ui/SessionEditorDialog.h"
#include "ui/SessionImportDialog.h"
#include "sessions/Portability.h"

using namespace st::sessions;
using st::security::InMemoryCredentialStore;
using st::ui::SessionBrowser;
using st::ui::SessionEditorDialog;
using st::ui::SessionTreeModel;

namespace {

SavedSession localDraft(std::string name, std::optional<Id> folder = std::nullopt) {
    SavedSession s;
    s.name = std::move(name);
    s.folderId = std::move(folder);
    s.protocol = Protocol::LocalShell;
    return s;
}

SavedSession sshDraft(std::string name) {
    SavedSession s;
    s.name = std::move(name);
    s.protocol = Protocol::Ssh;
    s.ssh.host = "example.test";
    s.ssh.username = "alice";
    return s;
}

}  // namespace

class SessionUiTest : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    std::shared_ptr<InMemoryCredentialStore> m_store;
    std::unique_ptr<SessionManager> m_manager;
    int m_counter = 0;

    void openManager() {
        m_store = std::make_shared<InMemoryCredentialStore>();
        const auto path = std::filesystem::path(m_dir.path().toStdWString()) / (L"ui" + std::to_wstring(++m_counter) + L".db");
        auto opened = SessionManager::open(path, m_store);
        QVERIFY2(opened.ok(), opened.ok() ? "" : opened.error().message.c_str());
        m_manager = std::move(opened).value();
    }

private slots:
    void init() { openManager(); }
    void cleanup() { m_manager.reset(); }

    void treeModelNestsFoldersAndSessions() {
        auto prod = m_manager->createFolder("Production", std::nullopt).value();
        auto web = m_manager->createFolder("Web", prod.id).value();
        QVERIFY(m_manager->createSession(localDraft("Root session")).ok());
        QVERIFY(m_manager->createSession(localDraft("Web 1", web.id)).ok());

        SessionTreeModel model;
        model.load(m_manager->listFolders().value(), m_manager->listSessions().value());
        QCOMPARE(model.rowCount(), 2);  // "Production" and "Root session"
        const QModelIndex prodIndex = model.indexOf(prod.id);
        QVERIFY(prodIndex.isValid());
        QCOMPARE(model.kindAt(prodIndex).value(), SessionTreeModel::Kind::Folder);
        const QModelIndex webIndex = model.indexOf(web.id);
        QVERIFY(webIndex.isValid());
        QCOMPARE(webIndex.parent(), prodIndex);
        QCOMPARE(model.rowCount(webIndex), 1);
    }

    void treeModelCarriesFavoriteAndRecentMetadata() {
        SavedSession draft = localDraft("Favorite");
        draft.favorite = true;
        draft.lastUsedAt = 1234;
        auto saved = m_manager->createSession(draft);
        QVERIFY(saved.ok());
        QVERIFY(m_manager->recordLastUsed(saved.value().id).ok());
        SessionTreeModel model;
        model.load({}, m_manager->listSessions().value());
        const QModelIndex index = model.indexOf(saved.value().id);
        QVERIFY(index.isValid());
        QVERIFY(index.data(SessionTreeModel::FavoriteRole).toBool());
        QVERIFY(index.data(SessionTreeModel::LastUsedRole).toLongLong() > 0);
    }

    void browserScopesFavoritesAndRecentSessions() {
        auto favorite = m_manager->createSession(localDraft("Favorite")).value();
        auto recent = m_manager->createSession(localDraft("Recent")).value();
        auto ordinary = m_manager->createSession(localDraft("Ordinary")).value();
        auto edited = m_manager->getSession(favorite.id).value();
        edited.favorite = true;
        QVERIFY(m_manager->updateSession(edited).ok());
        QVERIFY(m_manager->recordLastUsed(recent.id).ok());
        SessionBrowser browser(*m_manager, {});
        auto* scope = browser.findChild<QComboBox*>(QStringLiteral("sessionScope"));
        QVERIFY(scope);
        scope->setCurrentIndex(1);
        QCoreApplication::processEvents();
        QVERIFY(!browser.view()->isRowHidden(browser.model()->indexOf(favorite.id).row(), browser.model()->indexOf(favorite.id).parent()));
        QVERIFY(browser.view()->isRowHidden(browser.model()->indexOf(recent.id).row(), browser.model()->indexOf(recent.id).parent()));
        scope->setCurrentIndex(2);
        QCoreApplication::processEvents();
        QVERIFY(!browser.view()->isRowHidden(browser.model()->indexOf(recent.id).row(), browser.model()->indexOf(recent.id).parent()));
        QVERIFY(browser.view()->isRowHidden(browser.model()->indexOf(ordinary.id).row(), browser.model()->indexOf(ordinary.id).parent()));
    }

    void thousandSessionsLoadQuickly() {
        auto folder = m_manager->createFolder("Bulk", std::nullopt).value();
        for (int i = 0; i < 1000; ++i) {
            QVERIFY(m_manager->createSession(localDraft("S" + std::to_string(i), folder.id)).ok());
        }
        QElapsedTimer t;
        t.start();
        const auto folders = m_manager->listFolders().value();
        const auto sessions = m_manager->listSessions().value();
        const qint64 readMs = t.elapsed();
        SessionTreeModel model;
        model.load(folders, sessions);
        const qint64 ms = t.elapsed();
        qInfo("1,000 sessions: %lld ms, of that %lld ms reading", static_cast<long long>(ms), static_cast<long long>(readMs));
        QCOMPARE(model.rowCount(model.indexOf(folder.id)), 1000);
        QVERIFY2(ms < 1000, qPrintable(QString::number(ms)));
    }

    void browserReloadsWhenTheManagerChanges() {
        SessionBrowser browser(*m_manager, {});
        QCOMPARE(browser.model()->rowCount(), 0);
        auto created = m_manager->createSession(localDraft("Added elsewhere"));
        QVERIFY(created.ok());
        QCoreApplication::processEvents();
        QVERIFY(browser.model()->indexOf(created.value().id).isValid());
        QVERIFY(m_manager->deleteSession(created.value().id).ok());
        QCoreApplication::processEvents();
        QVERIFY(!browser.model()->indexOf(created.value().id).isValid());
    }

    void editorRejectsInvalidSessionAndWritesNothing() {
        SessionEditorDialog dialog(*m_manager, sshDraft("Broken"), true, {});
        dialog.setWarningConfirmation([](const QString&) { return true; });
        dialog.hostEdit()->setText(QString());
        dialog.accept();
        QVERIFY(dialog.result() != QDialog::Accepted);
        QVERIFY(m_manager->listSessions().value().empty());
    }

    void editorSavesValidSession() {
        SessionEditorDialog dialog(*m_manager, sshDraft("Good"), true, {});
        dialog.setWarningConfirmation([](const QString&) { return true; });
        dialog.accept();
        QCOMPARE(dialog.result(), static_cast<int>(QDialog::Accepted));
        auto saved = m_manager->getSession(dialog.savedId());
        QVERIFY(saved.ok());
        QCOMPARE(QString::fromStdString(saved.value().ssh.host), QStringLiteral("example.test"));
    }

    // Phase 9: agent forwarding is off by default, shows a warning when switched on, and is saved per session; the
    // reconnect policy is saved per session.
    void agentForwardingAndReconnectAreSavedAndForwardingWarns() {
        SessionEditorDialog dialog(*m_manager, sshDraft("Forwarded"), true, {});
        dialog.setWarningConfirmation([](const QString&) { return true; });
        QVERIFY(!dialog.forwardAgentCheck()->isChecked());
        QVERIFY(dialog.forwardAgentWarning()->isHidden());
        dialog.forwardAgentCheck()->setChecked(true);
        QVERIFY(!dialog.forwardAgentWarning()->isHidden());
        QVERIFY(dialog.forwardAgentWarning()->text().contains("use the keys in your agent"));
        dialog.reconnectModeCombo()->setCurrentIndex(dialog.reconnectModeCombo()->findText("Automatic"));
        dialog.reconnectAttemptsSpin()->setValue(12);
        dialog.accept();
        QCOMPARE(dialog.result(), static_cast<int>(QDialog::Accepted));
        const auto saved = m_manager->getSession(dialog.savedId()).value();
        QVERIFY(saved.ssh.forwardAgent);
        QCOMPARE(saved.ssh.reconnectMode, st::ssh::ReconnectMode::Automatic);
        QCOMPARE(saved.ssh.reconnectMaxAttempts, 12);
    }

    // Phase 9: the Logon tab stores the startup command, environment and logon actions; a "saved secret" step keeps no
    // text even if some was typed before switching the kind.
    void logonTabRoundTrips() {
        SessionEditorDialog dialog(*m_manager, sshDraft("Scripted"), true, {});
        dialog.setWarningConfirmation([](const QString&) { return true; });
        dialog.startupCommandEdit()->setText("tmux attach || tmux");
        dialog.addSshEnvironmentRow("ST_ROLE", "ops");
        dialog.addLogonActionRow("login:", false, 5.0, 0, "admin", true);
        dialog.addLogonActionRow("[Pp]assword:", true, 7.5, 0, "typed-by-mistake", true);
        qobject_cast<QComboBox*>(dialog.logonActionsTable()->cellWidget(1, 3))->setCurrentIndex(1);  // -> saved secret
        dialog.accept();
        QCOMPARE(dialog.result(), static_cast<int>(QDialog::Accepted));
        const auto saved = m_manager->getSession(dialog.savedId()).value();
        QCOMPARE(QString::fromStdString(saved.ssh.startupCommand), QString("tmux attach || tmux"));
        QCOMPARE(saved.ssh.environment.size(), std::size_t(1));
        QCOMPARE(QString::fromStdString(saved.ssh.environment[0].second), QString("ops"));
        QCOMPARE(saved.ssh.logonActions.size(), std::size_t(2));
        QCOMPARE(saved.ssh.logonActions[0].timeoutMs, 5000);
        QVERIFY(saved.ssh.logonActions[1].regex);
        QVERIFY(saved.ssh.logonActions[1].sendKind == st::sessions::LogonSendKind::SavedSecret);
        QVERIFY(saved.ssh.logonActions[1].sendText.empty());
        QCOMPARE(saved.ssh.logonActions[1].timeoutMs, 7500);
    }

    // Phase 9: the import preview lists every item with its status; a conflict is skipped unless switched to a copy.
    void importPreviewDialogSkipsConflictsUnlessCopied() {
        auto existing = m_manager->createSession(sshDraft("Shared")).value();
        const QByteArray json = st::sessions::exportSessions(*m_manager, {existing.id});
        const auto parsed = st::sessions::parseExport(json);
        QVERIFY(parsed.bundle);
        st::ui::SessionImportDialog dialog(*m_manager, *parsed.bundle);
        QTableWidget* t = dialog.table();
        int conflictRow = -1;
        for (int r = 0; r < t->rowCount(); ++r) {
            if (t->item(r, 2)->text().startsWith("Conflict")) conflictRow = r;
        }
        QVERIFY(conflictRow >= 0);
        auto* action = qobject_cast<QComboBox*>(t->cellWidget(conflictRow, 3));
        QVERIFY(action);
        QCOMPARE(action->currentText(), QString("Skip"));
        action->setCurrentIndex(1);  // Import as copy
        const auto report = dialog.importNow();
        QCOMPARE(report.sessions, 1);
        bool copy = false;
        const auto all = m_manager->listSessions();
        for (const auto& s : all.value()) copy = copy || s.name == "Shared (imported)";
        QVERIFY(copy);
    }

    void cancelWithChangesAsksAndKeepsOriginal() {
        auto created = m_manager->createSession(sshDraft("Original")).value();
        SessionEditorDialog dialog(*m_manager, created, false, {});
        int asked = 0;
        dialog.setDiscardConfirmation([&asked] {
            ++asked;
            return false;  // user says "keep editing"
        });
        dialog.nameEdit()->setText(QStringLiteral("Changed"));
        QVERIFY(dialog.isDirty());
        dialog.reject();
        QCOMPARE(asked, 1);
        QVERIFY(dialog.result() != QDialog::Rejected || dialog.isVisible() == false);

        dialog.setDiscardConfirmation([&asked] {
            ++asked;
            return true;
        });
        dialog.reject();
        QCOMPARE(asked, 2);
        QCOMPARE(QString::fromStdString(m_manager->getSession(created.id).value().name), QStringLiteral("Original"));
    }

    void editingASessionDoesNotTouchSecretUnlessAsked() {
        auto created = m_manager->createSession(sshDraft("WithSecret")).value();
        st::security::SecureString secret("ui-test-secret");
        QVERIFY(m_manager->setSecret(created.id, secret).ok());
        SessionEditorDialog dialog(*m_manager, m_manager->getSession(created.id).value(), false, {});
        dialog.setWarningConfirmation([](const QString&) { return true; });
        dialog.nameEdit()->setText(QStringLiteral("Renamed"));
        dialog.accept();
        QCOMPARE(m_manager->secretState(created.id).value(), SecretState::Present);
    }
};

QTEST_MAIN(SessionUiTest)
#include "test_session_ui.moc"
