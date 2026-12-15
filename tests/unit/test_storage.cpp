// Storage layer tests: connection configuration, errors, transactions, concurrency and crash recovery.
// Crash tests spawn this executable as a child ("--crash-writer") and terminate it with TerminateProcess.
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>
#include <atomic>
#include <filesystem>
#include <thread>

#include "slow_disk.h"
#include "storage/Database.h"

using namespace st::storage;

namespace {

std::filesystem::path pathIn(const QTemporaryDir& dir, const char* name) { return std::filesystem::path(dir.filePath(name).toStdWString()); }

QByteArray readFile(const std::filesystem::path& p) {
    QFile f(QString::fromStdWString(p.wstring()));
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

void makeTable(Database& db) { db.exec("CREATE TABLE t(id INTEGER PRIMARY KEY, v TEXT NOT NULL UNIQUE)"); }

// ---------------------------------------------------------------- child process
int crashWriter(const std::string& path, const std::string& mode) {
    auto db = Database::open(std::filesystem::path(std::wstring(path.begin(), path.end())));
    db->exec("CREATE TABLE IF NOT EXISTS t(id INTEGER PRIMARY KEY, v TEXT NOT NULL)");
    if (mode == "uncommitted") {
        {
            Transaction tx(*db);
            for (int i = 1; i <= 10; ++i) {
                auto s = db->prepare("INSERT INTO t(id, v) VALUES (?1, 'committed')");
                s.bind(1, i);
                s.run();
            }
            tx.commit();
        }
        Transaction open(*db);  // never committed
        for (int i = 11; i <= 20; ++i) {
            auto s = db->prepare("INSERT INTO t(id, v) VALUES (?1, 'uncommitted')");
            s.bind(1, i);
            s.run();
        }
        std::puts("READY");
        std::fflush(stdout);
        std::this_thread::sleep_for(std::chrono::minutes(5));
        return 0;
    }
    // "loop": commit rows 1,2,3,... one transaction each, forever (the parent kills us at a random moment).
    std::puts("READY");
    std::fflush(stdout);
    for (int i = 1;; ++i) {
        Transaction tx(*db);
        auto s = db->prepare("INSERT INTO t(id, v) VALUES (?1, ?2)");
        s.bind(1, i).bind(2, std::string(200, 'x'));
        s.run();
        tx.commit();
    }
}

}  // namespace

class TestStorage : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { QVERIFY(slowdisk::install()); }
    void sqliteVersionIsTheVendoredOne() {
        QCOMPARE(QString::fromStdString(Database::sqliteVersion()), QString("3.54.1"));
    }

    void createsMissingDatabaseWithSafeConfiguration() {
        QTemporaryDir dir;
        const auto path = pathIn(dir, "sub/dir/new.db");  // parent directories are created
        auto db = Database::open(path);
        QVERIFY(std::filesystem::exists(path));
        QCOMPARE(db->queryInt("PRAGMA foreign_keys").value_or(0), std::int64_t(1));
        QCOMPARE(QString::fromStdString(db->journalMode()), QString("wal"));
        QCOMPARE(db->queryInt("PRAGMA synchronous").value_or(-1), std::int64_t(2));  // FULL
        QCOMPARE(db->queryInt("PRAGMA trusted_schema").value_or(1), std::int64_t(0));
        QCOMPARE(db->queryInt("PRAGMA busy_timeout").value_or(0), std::int64_t(5000));
    }

    void walCanBeDisabled() {
        QTemporaryDir dir;
        OpenOptions o;
        o.preferWal = false;
        auto db = Database::open(pathIn(dir, "a.db"), o);
        QCOMPARE(QString::fromStdString(db->journalMode()), QString("delete"));
    }

    void missingFileWithoutCreateIsAnError() {
        QTemporaryDir dir;
        OpenOptions o;
        o.createIfMissing = false;
        try {
            (void)Database::open(pathIn(dir, "nope.db"), o);
            QFAIL("expected an error");
        } catch (const StorageError& e) {
            QCOMPARE(e.kind(), ErrorKind::Open);
        }
        QVERIFY(!std::filesystem::exists(pathIn(dir, "nope.db")));
    }

    void parameterValuesAreNeverInterpretedAsSql() {
        QTemporaryDir dir;
        auto db = Database::open(pathIn(dir, "a.db"));
        makeTable(*db);
        const std::string nasty = "x'); DROP TABLE t; --\" \n\t\\ \xd9\x85\xd8\xb1\xd8\xad\xd8\xa8\xd8\xa7";
        auto ins = db->prepare("INSERT INTO t(v) VALUES (?1)");
        ins.bind(1, nasty);
        ins.run();
        auto sel = db->prepare("SELECT v FROM t WHERE v = ?1");
        sel.bind(1, nasty);
        QVERIFY(sel.step());
        QVERIFY(sel.columnText(0) == nasty);
        QCOMPARE(db->queryInt("SELECT count(*) FROM t").value_or(0), std::int64_t(1));
    }

    void optionalsAndNullsRoundTrip() {
        QTemporaryDir dir;
        auto db = Database::open(pathIn(dir, "a.db"));
        db->exec("CREATE TABLE t(a TEXT, b INTEGER, c REAL)");
        auto ins = db->prepare("INSERT INTO t VALUES (?1, ?2, ?3)");
        ins.bind(1, std::optional<std::string>()).bind(2, std::optional<std::int64_t>(7)).bind(3, 2.5);
        ins.run();
        auto sel = db->prepare("SELECT a, b, c FROM t");
        QVERIFY(sel.step());
        QVERIFY(sel.columnIsNull(0));
        QVERIFY(!sel.columnOptionalText(0));
        QCOMPARE(sel.columnOptionalInt64(1).value_or(0), std::int64_t(7));
        QCOMPARE(sel.columnDouble(2), 2.5);
    }

    void constraintViolationsAreClassified() {
        QTemporaryDir dir;
        auto db = Database::open(pathIn(dir, "a.db"));
        makeTable(*db);
        db->exec("CREATE TABLE child(id INTEGER PRIMARY KEY, t_id INTEGER NOT NULL REFERENCES t(id))");
        db->exec("INSERT INTO t(v) VALUES ('a')");
        auto expectConstraint = [&](const char* sql) {
            try {
                db->exec(sql);
                QFAIL(sql);
            } catch (const StorageError& e) {
                QCOMPARE(e.kind(), ErrorKind::Constraint);
            }
        };
        expectConstraint("INSERT INTO t(v) VALUES ('a')");                    // UNIQUE
        expectConstraint("INSERT INTO t(v) VALUES (NULL)");                   // NOT NULL
        expectConstraint("INSERT INTO child(t_id) VALUES (999)");             // FOREIGN KEY (enforcement is on)
        db->exec("INSERT INTO child(t_id) VALUES (1)");
        expectConstraint("DELETE FROM t WHERE id = 1");                        // referenced row
    }

    void committedTransactionPersistsAndRolledBackOneDoesNot() {
        QTemporaryDir dir;
        auto db = Database::open(pathIn(dir, "a.db"));
        makeTable(*db);
        {
            Transaction tx(*db);
            db->exec("INSERT INTO t(v) VALUES ('kept')");
            QVERIFY(db->inTransaction());
            tx.commit();
        }
        {
            Transaction tx(*db);
            db->exec("INSERT INTO t(v) VALUES ('dropped')");
        }  // no commit
        QVERIFY(!db->inTransaction());
        QCOMPARE(db->queryInt("SELECT count(*) FROM t").value_or(0), std::int64_t(1));
    }

    void nestedTransactionsUseSavepoints() {
        QTemporaryDir dir;
        auto db = Database::open(pathIn(dir, "a.db"));
        makeTable(*db);
        Transaction outer(*db);
        db->exec("INSERT INTO t(v) VALUES ('outer')");
        {
            Transaction inner(*db);
            db->exec("INSERT INTO t(v) VALUES ('inner-rolled-back')");
        }  // inner rolls back only its own work
        {
            Transaction inner(*db);
            db->exec("INSERT INTO t(v) VALUES ('inner-kept')");
            inner.commit();
        }
        outer.commit();
        QCOMPARE(db->queryInt("SELECT count(*) FROM t").value_or(0), std::int64_t(2));
        QCOMPARE(db->queryInt("SELECT count(*) FROM t WHERE v = 'inner-rolled-back'").value_or(1), std::int64_t(0));
    }

    void failedStatementInsideTransactionLeavesNoPartialWrite() {
        QTemporaryDir dir;
        auto db = Database::open(pathIn(dir, "a.db"));
        makeTable(*db);
        try {
            Transaction tx(*db);
            db->exec("INSERT INTO t(v) VALUES ('one')");
            db->exec("INSERT INTO t(v) VALUES ('one')");  // violates UNIQUE
            tx.commit();
            QFAIL("expected a constraint error");
        } catch (const StorageError&) {
        }
        QCOMPARE(db->queryInt("SELECT count(*) FROM t").value_or(1), std::int64_t(0));
    }

    void connectionIsConfinedToItsThread() {
        QTemporaryDir dir;
        auto db = Database::open(pathIn(dir, "a.db"));
        std::optional<ErrorKind> kind;
        std::thread([&] {
            try {
                db->exec("SELECT 1");
            } catch (const StorageError& e) {
                kind = e.kind();
            }
        }).join();
        QVERIFY(kind.has_value());
        QCOMPARE(*kind, ErrorKind::Misuse);
    }

    // ------------------------------------------------------------ failure modes
    void garbageFileIsRejectedAndLeftUntouched() {
        QTemporaryDir dir;
        const auto path = pathIn(dir, "garbage.db");
        QFile f(QString::fromStdWString(path.wstring()));
        QVERIFY(f.open(QIODevice::WriteOnly));
        const QByteArray junk = QByteArray("this is definitely not an sqlite database, just user data\n").repeated(200);
        f.write(junk);
        f.close();
        try {
            (void)Database::open(path);
            QFAIL("expected an error");
        } catch (const StorageError& e) {
            QCOMPARE(e.kind(), ErrorKind::NotADatabase);
        }
        QCOMPARE(readFile(path), junk);  // never overwritten or "repaired"
        QVERIFY(!std::filesystem::exists(pathIn(dir, "garbage.db-wal")));
    }

    void damagedPageIsDetectedAndFileIsNotModified() {
        QTemporaryDir dir;
        const auto path = pathIn(dir, "damaged.db");
        {
            auto db = Database::open(path);
            makeTable(*db);
            Transaction tx(*db);
            for (int i = 0; i < 3000; ++i) {
                auto s = db->prepare("INSERT INTO t(v) VALUES (?1)");
                s.bind(1, "value-" + std::to_string(i) + std::string(40, 'z'));
                s.run();
            }
            tx.commit();
        }
        QFile f(QString::fromStdWString(path.wstring()));
        QVERIFY(f.open(QIODevice::ReadWrite));
        QVERIFY(f.size() > 40000);
        f.seek(8192 + 100);
        f.write(QByteArray(600, '\xFF'));  // smash the middle of a b-tree page
        f.close();
        const QByteArray before = readFile(path);
        try {
            auto db = Database::open(path);
            // Some damage is only noticed when the page is read; touching every row must not succeed silently.
            (void)db->queryInt("SELECT count(*), sum(length(v)) FROM t");
            QFAIL("damage went unnoticed");
        } catch (const StorageError& e) {
            QVERIFY2(e.kind() == ErrorKind::Corrupt || e.kind() == ErrorKind::NotADatabase, toString(e.kind()));
        }
        QCOMPARE(readFile(path), before);
    }

    void readOnlyDatabaseFailsWithAClearError() {
        QTemporaryDir dir;
        const auto path = pathIn(dir, "ro.db");
        {
            auto db = Database::open(path);
            makeTable(*db);
        }
        std::error_code ec;
        std::filesystem::permissions(path, std::filesystem::perms::owner_read, ec);  // sets the read-only attribute
        QVERIFY(!ec);
        try {
            auto db = Database::open(path);
            db->exec("INSERT INTO t(v) VALUES ('x')");
            QFAIL("a write to a read-only database must fail");
        } catch (const StorageError& e) {
            QVERIFY2(e.kind() == ErrorKind::ReadOnly || e.kind() == ErrorKind::Io || e.kind() == ErrorKind::Open, toString(e.kind()));
        }
        std::filesystem::permissions(path, std::filesystem::perms::owner_all, ec);
    }

    void explicitReadOnlyOpenReadsButNeverWrites() {
        QTemporaryDir dir;
        const auto path = pathIn(dir, "r.db");
        {
            auto db = Database::open(path);
            makeTable(*db);
            db->exec("INSERT INTO t(v) VALUES ('x')");
        }
        OpenOptions o;
        o.readOnly = true;
        auto db = Database::open(path, o);
        QCOMPARE(db->queryInt("SELECT count(*) FROM t").value_or(0), std::int64_t(1));
        try {
            db->exec("INSERT INTO t(v) VALUES ('y')");
            QFAIL("expected ReadOnly");
        } catch (const StorageError& e) {
            QCOMPARE(e.kind(), ErrorKind::ReadOnly);
        }
    }

    void lockedDatabaseTimesOutWithLockedError() {
        QTemporaryDir dir;
        const auto path = pathIn(dir, "lock.db");
        auto holder = Database::open(path);
        makeTable(*holder);
        OpenOptions o;
        o.busyTimeoutMs = 150;
        auto other = Database::open(path, o);
        Transaction hold(*holder);  // takes the write lock
        holder->exec("INSERT INTO t(v) VALUES ('held')");
        QElapsedTimer t;
        t.start();
        try {
            Transaction tx(*other);
            QFAIL("expected a lock error");
        } catch (const StorageError& e) {
            QCOMPARE(e.kind(), ErrorKind::Locked);
        }
        QVERIFY2(t.elapsed() >= 100 && t.elapsed() < 3000, QByteArray::number(t.elapsed()).constData());
        // With WAL a reader is not blocked by the writer.
        QCOMPARE(other->queryInt("SELECT count(*) FROM t").value_or(-1), std::int64_t(0));
        hold.commit();
        QCOMPARE(other->queryInt("SELECT count(*) FROM t").value_or(-1), std::int64_t(1));
    }

    void concurrentReadersAndOneWriter() {
        QTemporaryDir dir;
        const auto path = pathIn(dir, "conc.db");
        {
            auto db = Database::open(path);
            makeTable(*db);
        }
        constexpr int kRows = 1500;
        std::atomic<bool> done{false};
        std::atomic<int> readerErrors{0};
        std::atomic<std::int64_t> maxSeen{0};
        std::vector<std::thread> readers;
        for (int r = 0; r < 4; ++r) {
            readers.emplace_back([&] {
                try {
                    auto db = Database::open(path);
                    std::int64_t last = 0;
                    while (!done.load()) {
                        const auto n = db->queryInt("SELECT count(*) FROM t").value_or(-1);
                        if (n < last) ++readerErrors;  // a reader must never see data go backwards
                        last = n;
                        maxSeen = std::max<std::int64_t>(maxSeen, n);
                    }
                } catch (...) {
                    ++readerErrors;
                }
            });
        }
        int writerErrors = 0;
        std::thread writer([&] {
            try {
                auto db = Database::open(path);
                for (int i = 0; i < kRows; ++i) {
                    Transaction tx(*db);
                    auto s = db->prepare("INSERT INTO t(v) VALUES (?1)");
                    s.bind(1, "row-" + std::to_string(i));
                    s.run();
                    tx.commit();
                }
            } catch (...) {
                ++writerErrors;
            }
            done = true;
        });
        writer.join();
        for (auto& t : readers) t.join();
        QCOMPARE(writerErrors, 0);
        QCOMPARE(readerErrors.load(), 0);
        auto db = Database::open(path);
        QCOMPARE(db->queryInt("SELECT count(*) FROM t").value_or(0), std::int64_t(kRows));
        QCOMPARE(QString::fromStdString(db->queryText("PRAGMA integrity_check").value_or("")), QString("ok"));
    }

    void backupProducesAConsistentCopy() {
        QTemporaryDir dir;
        auto db = Database::open(pathIn(dir, "a.db"));
        makeTable(*db);
        db->exec("INSERT INTO t(v) VALUES ('one'), ('two')");
        const auto copy = pathIn(dir, "copy.db");
        db->backupTo(copy);
        auto b = Database::open(copy);
        QCOMPARE(b->queryInt("SELECT count(*) FROM t").value_or(0), std::int64_t(2));
    }

    void checkpointFoldsTheWalBackAndShrinksIt() {
        QTemporaryDir dir;
        const auto path = pathIn(dir, "a.db");
        auto db = Database::open(path);
        makeTable(*db);
        for (int i = 0; i < 200; ++i) {
            db->exec("INSERT INTO t(v) VALUES ('" + std::to_string(i) + "')");
        }
        auto wal = pathIn(dir, "a.db-wal");
        QVERIFY(std::filesystem::exists(wal) && std::filesystem::file_size(wal) > 0);
        db->checkpoint(true);
        QCOMPARE(std::filesystem::file_size(wal), std::uintmax_t(0));
    }

    // Phase 15: what the program notes on its own must not wait for the disk; what a person saves does.
    void onlyDurableCommitsWaitForTheDisk() {
        QTemporaryDir dir;
        const auto path = pathIn(dir, "a.db");
        auto db = Database::open(path);
        QCOMPARE(db->journalMode(), std::string("wal"));
        makeTable(*db);
        const auto waits = [&](auto durability, const char* value) {
            const int before = slowdisk::g_waits;
            Transaction tx(*db, durability);
            db->exec(std::string("INSERT INTO t(v) VALUES ('") + value + "')");
            tx.commit();
            return slowdisk::g_waits - before;
        };
        QVERIFY(waits(Durability::Durable, "a") > 0);
        QCOMPARE(waits(Durability::Relaxed, "b"), 0);
        QVERIFY(waits(Durability::Durable, "c") > 0);  // back to normal
        {
            Transaction tx(*db, Durability::Relaxed);
            db->exec("INSERT INTO t(v) VALUES ('rolled back')");
        }
        QCOMPARE(db->queryInt("PRAGMA synchronous").value_or(-1), std::int64_t(2));
        {
            // Inside a durable one it belongs to that one.
            const int before = slowdisk::g_waits;
            Transaction outer(*db);
            {
                Transaction inner(*db, Durability::Relaxed);
                db->exec("INSERT INTO t(v) VALUES ('d')");
                inner.commit();
            }
            outer.commit();
            QVERIFY(slowdisk::g_waits > before);
        }
        // Many of them: no wait either (SQLite would fold its journal back into the database now and then).
        const int before = slowdisk::g_waits;
        for (int i = 0; i < 600; ++i) {
            Transaction tx(*db, Durability::Relaxed);
            db->exec("INSERT INTO t(v) VALUES ('" + std::to_string(i) + std::string(6000, 'x') + "')");
            tx.commit();
        }
        QCOMPARE(slowdisk::g_waits - before, 0);
        db.reset();
        QVERIFY(!std::filesystem::exists(pathIn(dir, "a.db-wal")));
        db = Database::open(path);
        QCOMPARE(db->queryInt("SELECT count(*) FROM t").value_or(0), std::int64_t(604));
        db->startLog();  // what a program does at its start
        QCOMPARE(waits(Durability::Relaxed, "after a start"), 0);
    }

    // ------------------------------------------------------------ crash recovery
    void killedProcessLeavesCommittedDataAndDropsUncommittedData() {
        QTemporaryDir dir;
        const auto path = pathIn(dir, "crash.db");
        QProcess child;
        child.setProcessChannelMode(QProcess::MergedChannels);
        child.start(QCoreApplication::applicationFilePath(), {"--crash-writer", QString::fromStdWString(path.wstring()), "uncommitted"});
        QVERIFY(child.waitForStarted(10000));
        QByteArray out;
        QElapsedTimer t;
        t.start();
        while (!out.contains("READY") && t.elapsed() < 30000) {
            child.waitForReadyRead(200);
            out += child.readAll();
        }
        QVERIFY2(out.contains("READY"), out.constData());
        child.kill();  // TerminateProcess: no cleanup of any kind runs
        child.waitForFinished(10000);
        qInfo() << "after the kill: -wal exists =" << std::filesystem::exists(pathIn(dir, "crash.db-wal"));

        auto db = Database::open(path);  // recovers from the WAL
        QCOMPARE(db->queryInt("SELECT count(*) FROM t").value_or(-1), std::int64_t(10));
        QCOMPARE(db->queryInt("SELECT count(*) FROM t WHERE v = 'uncommitted'").value_or(-1), std::int64_t(0));
        QCOMPARE(QString::fromStdString(db->queryText("PRAGMA integrity_check").value_or("")), QString("ok"));
        // The recovered database is fully usable.
        db->exec("INSERT INTO t(id, v) VALUES (100, 'after')");
        QCOMPARE(db->queryInt("SELECT count(*) FROM t").value_or(-1), std::int64_t(11));
    }

    void killedDuringContinuousCommitsKeepsAConsistentPrefix() {
        QTemporaryDir dir;
        const auto path = pathIn(dir, "loop.db");
        for (int round = 0; round < 3; ++round) {
            QProcess child;
            child.setProcessChannelMode(QProcess::MergedChannels);
            child.start(QCoreApplication::applicationFilePath(), {"--crash-writer", QString::fromStdWString(path.wstring()), "loop"});
            QVERIFY(child.waitForStarted(10000));
            QByteArray out;
            QElapsedTimer t;
            t.start();
            while (!out.contains("READY") && t.elapsed() < 30000) {
                child.waitForReadyRead(100);
                out += child.readAll();
            }
            QThread::msleep(300 + round * 170);  // die at a different moment each time
            child.kill();
            child.waitForFinished(10000);

            auto db = Database::open(path);
            QCOMPARE(QString::fromStdString(db->queryText("PRAGMA integrity_check").value_or("")), QString("ok"));
            const auto count = db->queryInt("SELECT count(*) FROM t").value_or(-1);
            const auto max = db->queryInt("SELECT COALESCE(MAX(id), 0) FROM t").value_or(-2);
            QVERIFY2(count >= 0 && count == max, "committed rows must form a gap-free prefix");
            db->exec("DELETE FROM t");  // the next round restarts numbering at 1
        }
    }
};

int main(int argc, char** argv) {
    if (argc >= 4 && std::string(argv[1]) == "--crash-writer") {
        return crashWriter(argv[2], argv[3]);
    }
    QCoreApplication app(argc, argv);
    TestStorage test;
    return QTest::qExec(&test, argc, argv);
}

#include "test_storage.moc"
