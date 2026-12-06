#include <QtTest>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>
#include <vector>

#include "common/Logger.h"

namespace fs = std::filesystem;
using namespace st::log;

namespace {
std::string readAll(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}
}  // namespace

class TestLogger : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;

private slots:
    void parsesLevels() {
        QVERIFY(parseLevel("trace") == std::optional(Level::Trace));
        QVERIFY(parseLevel("WARNING") == std::optional(Level::Warning));
        QVERIFY(parseLevel("crit") == std::optional(Level::Critical));
        QVERIFY(!parseLevel("loud").has_value());
    }

    void writesFilteredRedactedSingleLineRecords() {
        QVERIFY(m_dir.isValid());
        const fs::path file = fs::path(m_dir.path().toStdString()) / "a.log";
        Logger logger;
        LoggerOptions opts;
        opts.file = file;
        opts.level = Level::Info;
        QVERIFY(logger.start(opts));
        logger.log(Level::Debug, "t", "filtered out");
        logger.log(Level::Info, "t", "hello\nforged line password=hunter2");
        logger.stop();

        const std::string text = readAll(file);
        QVERIFY(text.find("filtered out") == std::string::npos);
        QVERIFY(text.find("hunter2") == std::string::npos);
        QVERIFY(text.find("INFO  [t] hello forged line") != std::string::npos);
        QCOMPARE(std::count(text.begin(), text.end(), '\n'), 1);
    }

    void handlesConcurrentWriters() {
        const fs::path file = fs::path(m_dir.path().toStdString()) / "b.log";
        Logger logger;
        LoggerOptions opts;
        opts.file = file;
        opts.maxQueuedMessages = 100000;
        QVERIFY(logger.start(opts));
        std::vector<std::thread> threads;
        for (int t = 0; t < 4; ++t) {
            threads.emplace_back([&logger] {
                for (int i = 0; i < 500; ++i) {
                    logger.log(Level::Info, "mt", "message");
                }
            });
        }
        for (auto& th : threads) {
            th.join();
        }
        logger.stop();
        const std::string text = readAll(file);
        QCOMPARE(std::count(text.begin(), text.end(), '\n'), 2000);
        QCOMPARE(logger.droppedCount(), std::uint64_t{0});
    }

    void rotatesWhenFull() {
        const fs::path file = fs::path(m_dir.path().toStdString()) / "c.log";
        Logger logger;
        LoggerOptions opts;
        opts.file = file;
        opts.maxFileBytes = 1024;
        opts.rotatedFiles = 2;
        QVERIFY(logger.start(opts));
        for (int i = 0; i < 100; ++i) {
            logger.log(Level::Info, "rot", std::string(50, 'x'));
        }
        logger.stop();
        QVERIFY(fs::exists(file));
        QVERIFY(fs::exists(fs::path(file.string() + ".1")));
        QVERIFY(!fs::exists(fs::path(file.string() + ".3")));
    }

    void failsToStartOnBadPath() {
        Logger logger;
        LoggerOptions opts;
        opts.file = fs::path(m_dir.path().toStdString()) / "missing" / "dir" / "x.log";
        QVERIFY(!logger.start(opts));
    }
};

QTEST_APPLESS_MAIN(TestLogger)
#include "test_logger.moc"
