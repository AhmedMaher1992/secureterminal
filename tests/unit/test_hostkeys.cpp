#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>
#include <thread>

#include "security/HostKeyStore.h"
#include "security/Sha1.h"

using namespace st::security;

namespace {
HostKeyRecord rec(const char* host, std::uint16_t port, const char* type, const char* key) {
    return HostKeyRecord{host, port, type, key};
}
QString readAll(const QString& path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? QString::fromUtf8(f.readAll()) : QString();
}
}  // namespace

class TestHostKeys : public QObject {
    Q_OBJECT
private:
    // Behaviour every HostKeyStore must have.
    static void commonContract(HostKeyStore& store) {
        const auto k1 = rec("Example.COM", 22, "ssh-ed25519", "AAAAC3NzaC1lZDI1NTE5AAAAIK1");
        const auto k2 = rec("example.com", 22, "ssh-ed25519", "AAAAC3NzaC1lZDI1NTE5AAAAIK2");
        const auto rsa = rec("example.com", 22, "ssh-rsa", "AAAAB3NzaC1yc2EAAAARSA1");

        QCOMPARE(store.lookup(k1).match, HostKeyMatch::Unknown);
        QVERIFY(store.trustedKeyTypes("example.com", 22).empty());

        QVERIFY(store.add(k1));
        QCOMPARE(store.lookup(k1).match, HostKeyMatch::Match);
        QCOMPARE(store.lookup(rec("EXAMPLE.com", 22, "ssh-ed25519", "AAAAC3NzaC1lZDI1NTE5AAAAIK1")).match, HostKeyMatch::Match);

        // Same host, same type, different key: this is a CHANGED key, never an unknown one.
        const auto changed = store.lookup(k2);
        QCOMPARE(changed.match, HostKeyMatch::Changed);
        QCOMPARE(changed.stored.size(), std::size_t(1));
        QCOMPARE(QString::fromStdString(changed.stored[0].keyBase64), QString("AAAAC3NzaC1lZDI1NTE5AAAAIK1"));

        // A different key type for a known host is also not a match.
        QCOMPARE(store.lookup(rsa).match, HostKeyMatch::Changed);

        // add() must never overwrite an existing key of the same type.
        QVERIFY(!store.add(k2));
        QCOMPARE(store.lookup(k1).match, HostKeyMatch::Match);
        QVERIFY(store.add(k1));  // idempotent for the identical key

        // A second type can be added next to the first.
        QVERIFY(store.add(rsa));
        QCOMPARE(store.lookup(rsa).match, HostKeyMatch::Match);
        QCOMPARE(store.trustedKeyTypes("example.com", 22).size(), std::size_t(2));

        // Other host and other port are independent.
        QCOMPARE(store.lookup(rec("other.example", 22, "ssh-ed25519", "AAAAC3NzaC1lZDI1NTE5AAAAIK1")).match, HostKeyMatch::Unknown);
        QCOMPARE(store.lookup(rec("example.com", 2222, "ssh-ed25519", "AAAAC3NzaC1lZDI1NTE5AAAAIK1")).match, HostKeyMatch::Unknown);

        // Explicit replacement (user authorized) swaps all keys of the host.
        QVERIFY(store.replace(k2));
        QCOMPARE(store.lookup(k2).match, HostKeyMatch::Match);
        QCOMPARE(store.lookup(k1).match, HostKeyMatch::Changed);
        QCOMPARE(store.trustedKeyTypes("example.com", 22).size(), std::size_t(1));

        QCOMPARE(store.remove("example.com", 22), std::size_t(1));
        QCOMPARE(store.lookup(k2).match, HostKeyMatch::Unknown);
        QCOMPARE(store.remove("example.com", 22), std::size_t(0));
    }

private slots:
    void inMemoryContract() {
        InMemoryHostKeyStore store;
        commonContract(store);
    }
    void fileContract() {
        QTemporaryDir dir;
        KnownHostsFile store(dir.filePath("sub/dir/known_hosts").toStdString());  // parent directories are created
        commonContract(store);
    }

    void rejectsMalformedRecords() {
        InMemoryHostKeyStore mem;
        QTemporaryDir dir;
        KnownHostsFile file(dir.filePath("kh").toStdString());
        for (HostKeyStore* s : std::initializer_list<HostKeyStore*>{&mem, &file}) {
            QVERIFY(!s->add(rec("", 22, "ssh-ed25519", "AAAA")));
            QVERIFY(!s->add(rec("host", 22, "", "AAAA")));
            QVERIFY(!s->add(rec("host", 22, "ssh-ed25519", "")));
            QVERIFY(!s->add(rec("ho st", 22, "ssh-ed25519", "AAAA")));       // whitespace would corrupt the file format
            QVERIFY(!s->add(rec("host\nevil", 22, "ssh-ed25519", "AAAA")));  // line injection
            QVERIFY(!s->add(rec("a,b", 22, "ssh-ed25519", "AAAA")));
            QVERIFY(!s->add(rec("host", 22, "ssh-ed25519", "AA AA")));
        }
        QVERIFY(!QFile::exists(dir.filePath("kh")));
    }

    void fileFormatIsOpenSshCompatible() {
        QTemporaryDir dir;
        const QString path = dir.filePath("known_hosts");
        KnownHostsFile store(path.toStdString());
        QVERIFY(store.add(rec("Example.com", 22, "ssh-ed25519", "AAAAKEY1")));
        QVERIFY(store.add(rec("example.com", 2222, "ssh-ed25519", "AAAAKEY2")));
        QVERIFY(store.add(rec("::1", 22, "ecdsa-sha2-nistp256", "AAAAKEY3")));
        QVERIFY(store.add(rec("::1", 2200, "ecdsa-sha2-nistp256", "AAAAKEY4")));
        const QString text = readAll(path);
        QVERIFY(text.contains("example.com ssh-ed25519 AAAAKEY1\n"));
        QVERIFY(text.contains("[example.com]:2222 ssh-ed25519 AAAAKEY2\n"));
        QVERIFY(text.contains("::1 ecdsa-sha2-nistp256 AAAAKEY3\n"));
        QVERIFY(text.contains("[::1]:2200 ecdsa-sha2-nistp256 AAAAKEY4\n"));
        QCOMPARE(QString::fromStdString(KnownHostsFile::hostPattern("Host", 22)), QString("host"));
        QCOMPARE(QString::fromStdString(KnownHostsFile::hostPattern("Host", 2222)), QString("[host]:2222"));
    }

    void readsExistingOpenSshFileAndPreservesOtherLines() {
        QTemporaryDir dir;
        const QString path = dir.filePath("known_hosts");
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(
            "# my comment\r\n"
            "alpha.example,192.0.2.7 ssh-ed25519 AAAAALPHA comment text\r\n"
            "|1|c2FsdA==|aGFzaGVk ssh-ed25519 AAAAHASHED\n"
            "*.wild.example ssh-rsa AAAAWILD\n"
            "@cert-authority *.ca.example ssh-rsa AAAACA\n"
            "@revoked evil.example ssh-ed25519 AAAAEVIL\n"
            "\n");
        f.close();
        KnownHostsFile store(path.toStdString());
        QCOMPARE(store.lookup(rec("alpha.example", 22, "ssh-ed25519", "AAAAALPHA")).match, HostKeyMatch::Match);
        QCOMPARE(store.lookup(rec("192.0.2.7", 22, "ssh-ed25519", "AAAAALPHA")).match, HostKeyMatch::Match);
        QCOMPARE(store.lookup(rec("alpha.example", 22, "ssh-ed25519", "AAAAOTHER")).match, HostKeyMatch::Changed);
        QCOMPARE(store.lookup(rec("evil.example", 22, "ssh-ed25519", "AAAAEVIL")).match, HostKeyMatch::Revoked);
        // A revoked key must never be offered for acceptance, but a different key is merely unknown.
        QCOMPARE(store.lookup(rec("evil.example", 22, "ssh-ed25519", "AAAAGOOD")).match, HostKeyMatch::Unknown);
        // Hashed, wildcard and CA lines are not matched by this store (documented) ...
        QCOMPARE(store.lookup(rec("x.wild.example", 22, "ssh-rsa", "AAAAWILD")).match, HostKeyMatch::Unknown);

        // ... but are preserved byte-for-byte when the file is rewritten.
        QVERIFY(store.add(rec("new.example", 22, "ssh-ed25519", "AAAANEW")));
        QCOMPARE(store.remove("alpha.example", 22), std::size_t(1));
        const QString text = readAll(path);
        QVERIFY(text.contains("# my comment"));
        QVERIFY(text.contains("|1|c2FsdA==|aGFzaGVk ssh-ed25519 AAAAHASHED"));
        QVERIFY(text.contains("*.wild.example ssh-rsa AAAAWILD"));
        QVERIFY(text.contains("@cert-authority *.ca.example ssh-rsa AAAACA"));
        QVERIFY(text.contains("@revoked evil.example ssh-ed25519 AAAAEVIL"));
        QVERIFY(text.contains("new.example ssh-ed25519 AAAANEW"));
        // The other name on the shared line keeps its key.
        QVERIFY(text.contains("192.0.2.7 ssh-ed25519 AAAAALPHA"));
        QVERIFY(!text.contains("alpha.example"));
        QVERIFY(!QFile::exists(path + ".tmp"));
    }

    // Phase 9: OpenSSH hashed entries (HashKnownHosts / ssh-keygen -H) are matched. The lines below were produced by
    // Windows OpenSSH's `ssh-keygen -H` from "example.test" and "[example.test]:2222" entries.
    void hashedEntriesAreMatched() {
        QCOMPARE(QByteArray(reinterpret_cast<const char*>(st::security::sha1("abc").data()), 20).toHex(),
                 QByteArray("a9993e364706816aba3e25717850c26c9cd0d89d"));
        QCOMPARE(QByteArray(reinterpret_cast<const char*>(st::security::sha1("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq").data()), 20).toHex(),
                 QByteArray("84983e441c3bd26ebaae4aa1f95129e5e54670f1"));  // two padding blocks
        QCOMPARE(QByteArray(reinterpret_cast<const char*>(st::security::hmacSha1(std::string(20, '\x0b'), "Hi There").data()), 20).toHex(),
                 QByteArray("b617318655057264e28bc0b6fb378c8ef146be00"));  // RFC 2202 case 1
        QCOMPARE(QByteArray(reinterpret_cast<const char*>(st::security::hmacSha1("Jefe", "what do ya want for nothing?").data()), 20).toHex(),
                 QByteArray("effcdf6ae5eb2fa2d27416d5f184df9c259a7c79"));  // RFC 2202 case 2
        QCOMPARE(st::security::base64Decode("TWFu"), std::optional<std::string>("Man"));
        QVERIFY(!st::security::base64Decode("TW=u").has_value());

        QTemporaryDir dir;
        const QString path = dir.filePath("known_hosts");
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("|1|Mevdxau387HyfdsehIJvisVk73E=|inr24AiO/xVapx6+/6fc7ztBLbo= ssh-ed25519 "
                "AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJl\n"
                "|1|y5F48M16DE1mPvHxoBbP/9BAEVE=|3ryLdnD9WkVyuVxIqKT+LKHbz9s= ssh-ed25519 "
                "AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJm\n"
                "@revoked |1|Mevdxau387HyfdsehIJvisVk73E=|inr24AiO/xVapx6+/6fc7ztBLbo= ssh-rsa AAAAREVOKED\n");
        f.close();
        KnownHostsFile store(path.toStdString());
        const char* key22 = "AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJl";
        const char* key2222 = "AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJm";
        QCOMPARE(store.lookup(rec("example.test", 22, "ssh-ed25519", key22)).match, HostKeyMatch::Match);
        QCOMPARE(store.lookup(rec("EXAMPLE.test", 22, "ssh-ed25519", key22)).match, HostKeyMatch::Match);  // names are lower-cased
        QCOMPARE(store.lookup(rec("example.test", 2222, "ssh-ed25519", key2222)).match, HostKeyMatch::Match);
        QCOMPARE(store.lookup(rec("example.test", 22, "ssh-ed25519", key2222)).match, HostKeyMatch::Changed);
        QCOMPARE(store.lookup(rec("example.test", 22, "ssh-rsa", "AAAAREVOKED")).match, HostKeyMatch::Revoked);
        QCOMPARE(store.lookup(rec("other.test", 22, "ssh-ed25519", key22)).match, HostKeyMatch::Unknown);
        QCOMPARE(store.trustedKeyTypes("example.test", 22), std::vector<std::string>{"ssh-ed25519"});
        // add() never duplicates a hashed entry; replace() removes the hashed line and stores the new key in plain form.
        QVERIFY(store.add(rec("example.test", 22, "ssh-ed25519", key22)));
        QVERIFY(store.replace(rec("example.test", 2222, "ssh-ed25519", "AAAANEWKEY")));
        const QString text = readAll(path);
        QVERIFY(!text.contains("y5F48M16DE1mPvHxoBbP"));
        QVERIFY(text.contains("[example.test]:2222 ssh-ed25519 AAAANEWKEY"));
        QVERIFY(text.contains("|1|Mevdxau387HyfdsehIJvisVk73E="));
        QCOMPARE(text.count("\n"), 3);
    }

    void persistsAcrossInstances() {
        QTemporaryDir dir;
        const std::string path = dir.filePath("kh").toStdString();
        {
            KnownHostsFile a(path);
            QVERIFY(a.add(rec("persist.example", 22, "ssh-ed25519", "AAAAP")));
        }
        KnownHostsFile b(path);
        QCOMPARE(b.lookup(rec("persist.example", 22, "ssh-ed25519", "AAAAP")).match, HostKeyMatch::Match);
        QCOMPARE(b.lookup(rec("persist.example", 22, "ssh-ed25519", "AAAAQ")).match, HostKeyMatch::Changed);
    }

    void unicodePathWorks() {
        QTemporaryDir dir;
        KnownHostsFile store(dir.filePath(QString::fromUtf8("known_hosts_\xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7")).toStdString());
        QVERIFY(store.add(rec("uni.example", 22, "ssh-ed25519", "AAAAU")));
        QCOMPARE(store.lookup(rec("uni.example", 22, "ssh-ed25519", "AAAAU")).match, HostKeyMatch::Match);
    }

    void concurrentAddsAreSerialized() {
        QTemporaryDir dir;
        KnownHostsFile store(dir.filePath("kh").toStdString());
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t) {
            threads.emplace_back([&, t] {
                for (int i = 0; i < 25; ++i) {
                    const std::string host = "h" + std::to_string(t) + "-" + std::to_string(i) + ".example";
                    (void)store.add(rec(host.c_str(), 22, "ssh-ed25519", "AAAAC"));
                }
            });
        }
        for (auto& th : threads) th.join();
        int count = 0;
        for (int t = 0; t < 4; ++t)
            for (int i = 0; i < 25; ++i) {
                const std::string host = "h" + std::to_string(t) + "-" + std::to_string(i) + ".example";
                count += store.lookup(rec(host.c_str(), 22, "ssh-ed25519", "AAAAC")).match == HostKeyMatch::Match;
            }
        QCOMPARE(count, 100);
    }
};

QTEST_APPLESS_MAIN(TestHostKeys)
#include "test_hostkeys.moc"
