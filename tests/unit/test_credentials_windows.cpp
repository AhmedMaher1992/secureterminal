// The real Windows Credential Manager. Every test uses a unique service name and removes everything it
// created (also after a failing test), so nothing is left behind in the user's credential vault.
#include <QTemporaryDir>
#include <QtTest>
#include <set>

#include "platform/windows/WindowsCredentialStore.h"
#include "sessions/SessionManager.h"

using namespace st::security;
using st::platform::win::WindowsCredentialStore;
using namespace st::sessions;

namespace {

std::string secretText(const CredentialResult& r) { return r.secret ? std::string(r.secret->view()) : std::string("<none>"); }

}  // namespace

class TestWindowsCredentials : public QObject {
    Q_OBJECT
    WindowsCredentialStore m_store;
    std::string m_service;

    CredentialKey key(const std::string& account) const { return {m_service, account}; }

private slots:
    void init() { m_service = "SecureTerminal.Test." + newId(); }

    void cleanup() {
        const auto list = m_store.listAccounts(m_service);
        for (const auto& account : list.accounts) {
            (void)m_store.remove(key(account));
        }
        QVERIFY(m_store.listAccounts(m_service).accounts.empty());
    }

    void storeLoadOverwriteRemove() {
        QCOMPARE(int(m_store.store(key("a"), SecureString("first"))), int(CredentialStatus::Ok));
        auto r = m_store.load(key("a"));
        QCOMPARE(int(r.status), int(CredentialStatus::Ok));
        QCOMPARE(QString::fromStdString(secretText(r)), QString("first"));
        QCOMPARE(int(m_store.store(key("a"), SecureString("second"))), int(CredentialStatus::Ok));  // overwrite
        QCOMPARE(QString::fromStdString(secretText(m_store.load(key("a")))), QString("second"));
        QCOMPARE(m_store.listAccounts(m_service).accounts.size(), std::size_t(1));
        QCOMPARE(int(m_store.remove(key("a"))), int(CredentialStatus::Ok));
        QCOMPARE(int(m_store.load(key("a")).status), int(CredentialStatus::NotFound));
        QCOMPARE(int(m_store.remove(key("a"))), int(CredentialStatus::NotFound));  // already gone
    }

    void unknownAndWrongReferencesAreNotFound() {
        QCOMPARE(int(m_store.store(key("real"), SecureString("x"))), int(CredentialStatus::Ok));
        QCOMPARE(int(m_store.load(key("other")).status), int(CredentialStatus::NotFound));
        QCOMPARE(int(m_store.load({"SecureTerminal.Test.nobody", "real"}).status), int(CredentialStatus::NotFound));  // right account, wrong service
        QVERIFY(!m_store.load(key("other")).secret.has_value());
    }

    void unicodeAndLongSecretsRoundTrip() {
        const std::string unicode = "\xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7-\xe4\xb8\xad\xe6\x96\x87-\xf0\x9f\x94\x91-p@ss'\"w0rd";
        QCOMPARE(int(m_store.store(key("u"), SecureString(unicode))), int(CredentialStatus::Ok));
        QVERIFY(secretText(m_store.load(key("u"))) == unicode);
        const std::string longest(WindowsCredentialStore::kMaxSecretBytes, 'k');
        QCOMPARE(int(m_store.store(key("long"), SecureString(longest))), int(CredentialStatus::Ok));
        QVERIFY(secretText(m_store.load(key("long"))) == longest);
        const std::string tooLong(WindowsCredentialStore::kMaxSecretBytes + 1, 'k');
        QCOMPARE(int(m_store.store(key("toolong"), SecureString(tooLong))), int(CredentialStatus::InvalidArgument));
        QCOMPARE(int(m_store.load(key("toolong")).status), int(CredentialStatus::NotFound));
    }

    void invalidKeysAreRejectedWithoutTouchingTheVault() {
        QCOMPARE(int(m_store.store({"", "a"}, SecureString("x"))), int(CredentialStatus::InvalidArgument));
        QCOMPARE(int(m_store.store(key(""), SecureString("x"))), int(CredentialStatus::InvalidArgument));
        QCOMPARE(int(m_store.store(key("a*"), SecureString("x"))), int(CredentialStatus::InvalidArgument));  // wildcard
        QCOMPARE(int(m_store.load(key("")).status), int(CredentialStatus::InvalidArgument));
        QCOMPARE(int(m_store.remove(key("*"))), int(CredentialStatus::InvalidArgument));
        QCOMPARE(int(m_store.listAccounts("a*").status), int(CredentialStatus::InvalidArgument));
    }

    void listingOnlyReturnsAccountsOfTheRequestedService() {
        QCOMPARE(int(m_store.store(key("one"), SecureString("1"))), int(CredentialStatus::Ok));
        QCOMPARE(int(m_store.store(key("two"), SecureString("2"))), int(CredentialStatus::Ok));
        const std::string other = m_service + ".Other";
        QCOMPARE(int(m_store.store({other, "three"}, SecureString("3"))), int(CredentialStatus::Ok));
        const auto mine = m_store.listAccounts(m_service);
        QCOMPARE(int(mine.status), int(CredentialStatus::Ok));
        QCOMPARE(std::set<std::string>(mine.accounts.begin(), mine.accounts.end()), (std::set<std::string>{"one", "two"}));
        QVERIFY(m_store.listAccounts("SecureTerminal.Test.never-used-" + newId()).accounts.empty());
        (void)m_store.remove({other, "three"});
    }

    void aSessionManagerWorksEndToEndWithTheRealStore() {
        QTemporaryDir dir;
        auto store = std::make_shared<WindowsCredentialStore>();
        ManagerOptions o;
        o.credentialService = m_service;
        auto opened = SessionManager::open(std::filesystem::path(dir.filePath("s.db").toStdWString()), store, o);
        QVERIFY2(opened.ok(), opened.ok() ? "" : opened.error().message.c_str());
        auto& m = *opened.value();
        SavedSession s;
        s.name = "srv";
        s.protocol = Protocol::Ssh;
        s.ssh.host = "h.example.com";
        s.ssh.username = "u";
        s.ssh.auth = SshAuthMethod::Password;
        const Id id = m.createSession(s).value().id;
        QVERIFY(m.setSecret(id, SecureString("Vault-P4ss!")).ok());
        QVERIFY(m.secretState(id).value() == SecretState::Present);
        auto loaded = m.loadSecret(id);
        QVERIFY(loaded.ok() && loaded.value().secret.has_value());
        QCOMPARE(QString::fromStdString(std::string(loaded.value().secret->view())), QString("Vault-P4ss!"));
        QCOMPARE(store->listAccounts(m_service).accounts.size(), std::size_t(1));
        // deleting the Credential Manager entry behind the application's back is detected
        QCOMPARE(int(store->remove(m.keyFor(*m.getSession(id).value().credentialRef))), int(CredentialStatus::Ok));
        QVERIFY(m.secretState(id).value() == SecretState::Missing);
        QVERIFY(m.setSecret(id, SecureString("again")).ok());
        QVERIFY(m.deleteSession(id).ok());
        QVERIFY(store->listAccounts(m_service).accounts.empty());  // deleting the session deletes the secret
    }
};

QTEST_APPLESS_MAIN(TestWindowsCredentials)
#include "test_credentials_windows.moc"
