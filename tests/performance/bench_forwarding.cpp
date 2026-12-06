// Repeatable forwarding benchmark and soak test. Run from a Release build:
//   bench_forwarding [--out results.txt] [--soak-minutes N]
// It starts local asyncssh servers (jump 1, jump 2, target) and an echo server, so the Python server's speed is part of every
// throughput number; the "loopback baseline" line (raw TCP echo without SSH) shows the ceiling of the measuring setup itself.
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QTextStream>
#include <QTimer>
#include <atomic>
#include <thread>

#include "fwd_fixture.h"
#include "ssh_fixture.h"

using namespace fwdtest;

namespace {
constexpr const char* kPw = "bench-pw";
QTextStream* g_out = nullptr;
void line(const QString& s) {
    qInfo().noquote() << s;
    if (g_out) *g_out << s << "\n", g_out->flush();
}

std::shared_ptr<sftptest::ScriptedInteraction> interaction() {
    struct Hops : sftptest::ScriptedInteraction {
        std::optional<st::security::SecureString> hopPassword(const st::ssh::JumpHop&, std::size_t, st::ssh::PasswordReason, std::stop_token) override {
            return st::security::SecureString(passwordValue);
        }
    };
    auto i = std::make_shared<Hops>();
    i->passwordValue = kPw;
    i->hostKey = st::ssh::HostKeyDecision::AcceptAndSave;
    return i;
}

st::ssh::JumpHop hop(quint16 port, const char* user) {
    st::ssh::JumpHop h;
    h.host = "127.0.0.1";
    h.port = port;
    h.username = user;
    h.authMethods = {{st::ssh::AuthMethodKind::Password, {}}};
    return h;
}

struct Env {
    sshtest::PyServer j1, j2, target;
    EchoServer echo;
    QTemporaryDir dir;
    bool start() {
        if (!echo.start()) return false;
        const auto args = [&](const char* name, const char* user) {
            return QStringList{"--host-key", dir.filePath(name), "--user", user, "--password", kPw, "--forwarding"};
        };
        return j1.start(args("h1", "j1")) && j2.start(args("h2", "j2")) && target.start(args("h3", "tester"));
    }
    st::ssh::SshSessionConfig config(int hops) {
        auto c = sftptest::passwordConfig(target.port(), "tester");
        if (hops >= 1) c.jumpChain.push_back(hop(j1.port(), "j1"));
        if (hops >= 2) c.jumpChain.push_back(hop(j2.port(), "j2"));
        return c;
    }
    std::unique_ptr<FwdRig> connect(int hops, ForwardLimits limits = {}) {
        auto rig = std::make_unique<FwdRig>(config(hops), std::make_shared<st::security::InMemoryHostKeyStore>(), interaction(), limits);
        return rig->waitReady(60000) ? std::move(rig) : nullptr;
    }
};

double mbps(qint64 bytes, double seconds) { return seconds > 0 ? static_cast<double>(bytes) / 1e6 / seconds : 0; }
}  // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QString outPath;
    int soakMinutes = 0;
    for (int i = 1; i < argc; ++i) {
        const QString a = argv[i];
        if (a == "--out" && i + 1 < argc) outPath = argv[++i];
        if (a == "--soak-minutes" && i + 1 < argc) soakMinutes = QString(argv[++i]).toInt();
    }
    QFile outFile(outPath);
    QTextStream outStream(&outFile);
    if (!outPath.isEmpty() && outFile.open(QIODevice::WriteOnly | QIODevice::Text)) g_out = &outStream;

    Env env;
    if (!env.start()) {
        line("cannot start the test servers (need Python with asyncssh)");
        return 2;
    }
    line(QStringLiteral("# forwarding benchmark, %1 build").arg(
#ifdef NDEBUG
        "Release"
#else
        "Debug"
#endif
        ));

    // loopback baseline: the echo server alone, no SSH
    for (qint64 mb : {1, 10, 100}) {
        Conn c;
        c.open("127.0.0.1", env.echo.port());
        const auto r = echoRoundTrip(c, mb << 20, 120000);
        line(QStringLiteral("baseline raw TCP echo %1 MB: %2 s, %3 MB/s each way, ok=%4").arg(mb).arg(r.seconds, 0, 'f', 2).arg(mbps(mb << 20, r.seconds), 0, 'f', 1).arg(r.ok));
    }

    // startup / shutdown latency
    {
        QList<double> connectMs, ruleMs, stopMs, shutdownMs;
        for (int i = 0; i < 5; ++i) {
            const qint64 t0 = nowMs();
            auto rig = env.connect(0);
            if (!rig) continue;
            connectMs << double(nowMs() - t0);
            const qint64 t1 = nowMs();
            const auto id = rig->add(localRule("lat", env.echo.port()));
            ruleMs << double(nowMs() - t1);
            const qint64 t2 = nowMs();
            (void)rig->service->stopRule(id);
            rig->waitRule(id, ForwardState::Stopped);
            stopMs << double(nowMs() - t2);
            const qint64 t3 = nowMs();
            rig->service->requestDisconnect();
            rig->service->waitForFinished(std::chrono::milliseconds(5000));
            shutdownMs << double(nowMs() - t3);
        }
        const auto avg = [](const QList<double>& l) { double s = 0; for (double d : l) s += d; return l.isEmpty() ? 0 : s / l.size(); };
        line(QStringLiteral("latency (5 runs, direct): SSH connect+login %1 ms, rule start %2 ms, rule stop %3 ms, service shutdown %4 ms")
                 .arg(avg(connectMs), 0, 'f', 0).arg(avg(ruleMs), 0, 'f', 0).arg(avg(stopMs), 0, 'f', 0).arg(avg(shutdownMs), 0, 'f', 0));
        for (int hops : {1, 2}) {
            const qint64 t0 = nowMs();
            auto rig = env.connect(hops);
            line(QStringLiteral("latency: SSH connect+login through %1 jump host(s): %2 ms").arg(hops).arg(nowMs() - t0));
        }
    }

    // throughput and memory
    for (int hops : {0, 1, 2}) {
        auto rig = env.connect(hops);
        if (!rig) { line("connect failed"); continue; }
        const auto id = rig->add(localRule("tp", env.echo.port()));
        for (qint64 mb : {1, 10, 100}) {
            Conn c;
            c.open("127.0.0.1", rig->service->status(id)->boundPort);
            const auto r = echoRoundTrip(c, mb << 20, 300000);
            line(QStringLiteral("throughput %1 hop(s), %2 MB round trip: %3 s, %4 MB/s each way, ok=%5, sha256 match=%6, working set +%7 MiB")
                     .arg(hops).arg(mb).arg(r.seconds, 0, 'f', 2).arg(mbps(mb << 20, r.seconds), 0, 'f', 1).arg(r.ok)
                     .arg(r.sentHash == r.receivedHash).arg(r.workingSetGrowthMiB, 0, 'f', 1));
        }
        line(QStringLiteral("  service buffers at rest: %1 bytes, active streams %2").arg(rig->service->bufferedBytes()).arg(rig->service->activeStreams()));
    }

    // 100 simultaneous connections + SOCKS5 setup latency
    {
        auto rig = env.connect(0);
        const auto id = rig->add(localRule("many", env.echo.port()));
        const auto sid = rig->add(dynamicRule("socks"));
        const quint16 lp = rig->service->status(id)->boundPort, sp = rig->service->status(sid)->boundPort;
        std::vector<std::unique_ptr<Conn>> conns;
        const qint64 t0 = nowMs();
        int ok = 0;
        for (int i = 0; i < 100; ++i) {
            conns.push_back(std::make_unique<Conn>());
            if (conns.back()->open("127.0.0.1", lp) && conns.back()->sendAll(QByteArray(16, char('a' + i % 26)))) ++ok;
        }
        int echoed = 0;
        for (auto& c : conns) echoed += c->recvExactly(16, 30000).size() == 16;
        line(QStringLiteral("100 simultaneous local-forward connections: %1 opened, %2 echoed in %3 ms (limit per rule %4), buffered %5 KiB, threads %6")
                 .arg(ok).arg(echoed).arg(nowMs() - t0).arg(rig->service->limits().maxConnectionsPerRule).arg(rig->service->bufferedBytes() / 1024).arg(processThreadCount()));
        conns.clear();
        QList<double> setup;
        for (int i = 0; i < 20; ++i) {
            Conn c;
            const qint64 s = nowMs();
            if (socksConnect(c, sp, ipv4Bytes(127, 0, 0, 1), 1, env.echo.port()) == 0) setup << double(nowMs() - s);
        }
        double sum = 0, mx = 0;
        for (double d : setup) { sum += d; mx = std::max(mx, d); }
        line(QStringLiteral("SOCKS5 CONNECT setup (20 sequential): avg %1 ms, max %2 ms").arg(setup.isEmpty() ? 0 : sum / setup.size(), 0, 'f', 1).arg(mx, 0, 'f', 0));
        std::vector<std::unique_ptr<Conn>> socks;
        int socksOk = 0;
        for (int i = 0; i < 100; ++i) {
            socks.push_back(std::make_unique<Conn>());
            socksOk += socksConnect(*socks.back(), sp, ipv4Bytes(127, 0, 0, 1), 1, env.echo.port()) == 0;
        }
        line(QStringLiteral("100 simultaneous SOCKS5 connections: %1 established (limit %2)").arg(socksOk).arg(rig->service->limits().maxSocksConnections));
    }

    // GUI event-loop latency while 100 MB is forwarded (this thread plays the GUI thread, a helper drives the transfer)
    {
        auto rig = env.connect(0);
        const auto id = rig->add(localRule("gui", env.echo.port()));
        const quint16 port = rig->service->status(id)->boundPort;
        std::atomic<bool> done{false};
        EchoResult result;
        std::thread driver([&] {
            Conn c;
            c.open("127.0.0.1", port);
            result = echoRoundTrip(c, qint64(100) << 20, 300000);
            done = true;
        });
        qint64 last = nowMs(), worst = 0;
        int ticks = 0;
        QTimer tick;
        tick.setInterval(5);
        QObject::connect(&tick, &QTimer::timeout, [&] {
            const qint64 n = nowMs();
            worst = std::max(worst, n - last);
            last = n;
            ++ticks;
            if (done) QCoreApplication::quit();
        });
        tick.start();
        QCoreApplication::exec();
        driver.join();
        line(QStringLiteral("GUI event-loop gap during 100 MB forwarding: worst %1 ms over %2 ticks (5 ms timer), transfer %3 s ok=%4")
                 .arg(worst).arg(ticks).arg(result.seconds, 0, 'f', 1).arg(result.ok));
    }

    // soak
    if (soakMinutes > 0) {
        line(QStringLiteral("# soak %1 minutes: persistent connection with traffic + repeated opens/closes and rule start/stop").arg(soakMinutes));
        auto rig = env.connect(1);
        if (!rig) { line("soak: connect failed"); return 1; }
        const auto fixed = rig->add(localRule("soak-fixed", env.echo.port()));
        const auto socks = rig->add(dynamicRule("soak-socks"));
        const qint64 end = nowMs() + qint64(soakMinutes) * 60000;
        qint64 nextSample = 0, cycles = 0, errors = 0, bytes = 0;
        const double ws0 = sftptest::workingSetMiB();
        Conn longLived;
        longLived.open("127.0.0.1", rig->service->status(fixed)->boundPort);
        const QByteArray chunk = sftptest::pseudoRandom(64 * 1024, 99);
        while (nowMs() < end) {
            // persistent stream traffic
            if (!longLived.sendAll(chunk, 10000) || longLived.recvExactly(static_cast<std::size_t>(chunk.size()), 10000) != chunk) {
                ++errors;
                longLived.close();
                longLived.open("127.0.0.1", rig->service->status(fixed)->boundPort);
            } else {
                bytes += chunk.size() * 2;
            }
            // churn: open/close plain and SOCKS connections
            for (int i = 0; i < 4; ++i) {
                Conn c;
                if (!c.open("127.0.0.1", rig->service->status(fixed)->boundPort) || !c.sendAll("x") || c.recvExactly(1, 10000).size() != 1) ++errors;
                Conn s;
                if (socksConnect(s, rig->service->status(socks)->boundPort, ipv4Bytes(127, 0, 0, 1), 1, env.echo.port()) != 0 || !s.sendAll("y") || s.recvExactly(1, 10000).size() != 1) ++errors;
            }
            // every 50th cycle restart a rule
            if (++cycles % 50 == 0) {
                const auto tmp = rig->add(localRule("soak-tmp" + std::to_string(cycles), env.echo.port()));
                if (!tmp.empty()) { (void)rig->service->stopRule(tmp); rig->waitRule(tmp, ForwardState::Stopped); (void)rig->service->removeRule(tmp); } else ++errors;
            }
            if (nowMs() >= nextSample) {
                nextSample = nowMs() + 30000;
                line(QStringLiteral("soak t=%1s cycles=%2 errors=%3 MB=%4 ws=%5MiB(+%6) threads=%7 handles=%8 streams=%9 buffered=%10KiB state=%11")
                         .arg((nowMs() - (end - qint64(soakMinutes) * 60000)) / 1000).arg(cycles).arg(errors).arg(bytes / 1000000)
                         .arg(sftptest::workingSetMiB(), 0, 'f', 1).arg(sftptest::workingSetMiB() - ws0, 0, 'f', 1).arg(processThreadCount()).arg(processHandleCount())
                         .arg(rig->service->activeStreams()).arg(rig->service->bufferedBytes() / 1024).arg(QString::fromLatin1(toString(rig->service->state()))));
            }
        }
        line(QStringLiteral("soak finished: cycles=%1 errors=%2 transferred=%3 MB service state=%4").arg(cycles).arg(errors).arg(bytes / 1000000).arg(QString::fromLatin1(toString(rig->service->state()))));
    }
    return 0;
}
