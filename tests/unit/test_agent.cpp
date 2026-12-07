// Phase 9 part 3: SSH agent support on Windows without Docker: the agent protocol helpers, the named-pipe client against
// a scripted fake agent (identities, sign, refusal, slow agent, disconnect mid-request, malformed reply), Pageant's
// WM_COPYDATA transport against a fake Pageant window, and the in-process bridge libssh talks to.
#include <QtTest>
#include <atomic>
#include <thread>

#include <winsock2.h>
#include <windows.h>

#include "agent_fixture.h"
#include "ssh/agent/AgentBridge.h"
#include "ssh/agent/AgentProtocol.h"
#include "ssh/agent/WindowsAgent.h"

using namespace std::chrono_literals;
namespace ag = st::ssh::agent;

namespace {

std::string u32(std::uint32_t v) {
    return std::string{static_cast<char>(v >> 24), static_cast<char>(v >> 16), static_cast<char>(v >> 8), static_cast<char>(v)};
}
std::string sshString(const std::string& s) { return u32(static_cast<std::uint32_t>(s.size())) + s; }
std::string signRequest(const std::string& keyBlob, const std::string& data) {
    return std::string(1, static_cast<char>(ag::kSignRequest)) + sshString(keyBlob) + sshString(data) + u32(0);
}
std::string identitiesRequest() { return std::string(1, static_cast<char>(ag::kRequestIdentities)); }

// A window named like Pageant that answers WM_COPYDATA requests through the named file mapping, as Pageant does.
class FakePageant {
public:
    FakePageant() {
        m_thread = std::thread([this] { run(); });
        while (!m_ready.load()) std::this_thread::sleep_for(5ms);
    }
    ~FakePageant() {
        PostThreadMessageW(m_threadId, WM_QUIT, 0, 0);
        m_thread.join();
    }
    std::atomic<int> requests{0};
    std::atomic<int> lastType{-1};

private:
    static LRESULT CALLBACK proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_COPYDATA) {
            auto* self = reinterpret_cast<FakePageant*>(GetWindowLongPtrW(w, GWLP_USERDATA));
            const auto* cds = reinterpret_cast<const COPYDATASTRUCT*>(lp);
            if (cds->dwData != 0x804e50ba) return 0;
            HANDLE m = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, static_cast<const char*>(cds->lpData));
            if (m == nullptr) return 0;
            auto* view = static_cast<unsigned char*>(MapViewOfFile(m, FILE_MAP_WRITE, 0, 0, 0));
            if (view != nullptr) {
                self->requests.fetch_add(1);
                self->lastType.store(view[4]);
                // IDENTITIES_ANSWER with no keys; FAILURE for anything else.
                const unsigned char ids[] = {0, 0, 0, 5, 12, 0, 0, 0, 0};
                const unsigned char fail[] = {0, 0, 0, 1, 5};
                if (view[4] == 11) std::memcpy(view, ids, sizeof ids);
                else std::memcpy(view, fail, sizeof fail);
                UnmapViewOfFile(view);
            }
            CloseHandle(m);
            return 1;
        }
        return DefWindowProcW(w, msg, wp, lp);
    }
    void run() {
        m_threadId = GetCurrentThreadId();
        WNDCLASSW wc{};
        wc.lpfnWndProc = &FakePageant::proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"Pageant";
        RegisterClassW(&wc);
        HWND w = CreateWindowW(L"Pageant", L"Pageant", 0, 0, 0, 0, 0, nullptr, nullptr, wc.hInstance, nullptr);
        SetWindowLongPtrW(w, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        MSG msg;
        PeekMessageW(&msg, nullptr, 0, 0, PM_NOREMOVE);  // creates the queue before announcing readiness
        m_ready.store(true);
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) DispatchMessageW(&msg);
        DestroyWindow(w);
        UnregisterClassW(L"Pageant", wc.hInstance);
    }
    std::thread m_thread;
    DWORD m_threadId = 0;
    std::atomic<bool> m_ready{false};
};

}  // namespace

class TestAgent : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    std::optional<sshtest::KeyPair> m_key;

    ag::AgentSource pipeSource(const agenttest::FakeAgent& a) const { return {ag::AgentKind::Pipe, a.pipePath()}; }
    std::unique_ptr<ag::AgentConnection> connect(const agenttest::FakeAgent& a) {
        auto c = ag::connectAgent(pipeSource(a));
        if (auto* e = std::get_if<std::string>(&c)) {
            qWarning() << e->c_str();
            return nullptr;
        }
        return std::move(std::get<std::unique_ptr<ag::AgentConnection>>(c));
    }
    bool startAgent(agenttest::FakeAgent& a, const QString& mode) {
        return a.start({m_key->privatePath}, mode, m_dir.path());
    }

private slots:
    void initTestCase() {
        QVERIFY(m_dir.isValid());
        m_key = sshtest::generateKey(m_dir.path(), "agent_ed25519", "ed25519");
        if (!m_key) QSKIP("ssh-keygen is required to create the agent key");
        if (sshtest::pythonWithAsyncssh().isEmpty()) QSKIP("Python with asyncssh/cryptography is required for the fake agent");
    }

    // -------------------------------------------------------------------------------------------- protocol
    void framesAreCutAcrossArbitraryPieces() {
        const std::string stream = ag::frame("\x0b") + ag::frame(std::string(1000, 'x')) + ag::failureFrame();
        ag::FrameReader r;
        std::vector<std::string> bodies;
        std::string body;
        for (char c : stream) {
            r.append(&c, 1);
            while (r.next(body) == ag::FrameReader::Status::Frame) bodies.push_back(body);
        }
        QCOMPARE(bodies.size(), std::size_t(3));
        QCOMPARE(bodies[1].size(), std::size_t(1000));
        QCOMPARE(static_cast<int>(bodies[2][0]), 5);
    }

    void oversizedAndEmptyFramesAreRecognised() {
        ag::FrameReader r;
        const std::string big = u32(static_cast<std::uint32_t>(ag::kMaxMessage + 1));
        r.append(big.data(), big.size());
        std::string body;
        QCOMPARE(r.next(body), ag::FrameReader::Status::TooLarge);
        ag::FrameReader e;
        const std::string empty = u32(0);
        e.append(empty.data(), empty.size());
        QCOMPARE(e.next(body), ag::FrameReader::Status::Empty);
    }

    void onlyListingAndSigningArePassedOn() {
        QVERIFY(ag::isAllowedRequest(ag::kRequestIdentities));
        QVERIFY(ag::isAllowedRequest(ag::kSignRequest));
        for (int t : {1, 9, 17, 18, 19, 20, 21, 22, 23, 25, 26, 27, 0, 255}) {
            QVERIFY2(!ag::isAllowedRequest(static_cast<std::uint8_t>(t)), qPrintable(QString::number(t)));
        }
    }

    void pipePathsAreValidated() {
        QVERIFY(ag::isValidAgentPipePath(R"(\\.\pipe\openssh-ssh-agent)"));
        QVERIFY(!ag::isValidAgentPipePath(R"(\\server\pipe\agent)"));  // remote pipes are never used
        QVERIFY(!ag::isValidAgentPipePath(R"(\\.\pipe\)"));
        QVERIFY(!ag::isValidAgentPipePath(R"(\\.\pipe\a\b)"));
        QVERIFY(!ag::isValidAgentPipePath("C:\\temp\\agent.sock"));
        st::ssh::SshSessionConfig c;
        c.host = "h";
        c.username = "u";
        c.agentSource = {ag::AgentKind::Pipe, R"(\\remote\pipe\x)"};
        QVERIFY(st::ssh::validate(c).has_value());
    }

    void identitiesAnswerParses() {
        const std::string blob = sshString("ssh-ed25519") + sshString(std::string(32, 'k'));
        const std::string answer = std::string(1, '\x0c') + u32(1) + sshString(blob) + sshString("me@host");
        const auto ids = ag::parseIdentities(answer);
        QVERIFY(ids.has_value());
        QCOMPARE(ids->size(), std::size_t(1));
        QCOMPARE(QString::fromStdString((*ids)[0].keyType()), QString("ssh-ed25519"));
        QCOMPARE(QString::fromStdString((*ids)[0].comment), QString("me@host"));
        QVERIFY(!ag::parseIdentities(answer.substr(0, answer.size() - 3)).has_value());  // truncated
        QVERIFY(!ag::parseIdentities(std::string(1, '\x0c') + u32(5000000)).has_value());
    }

    // ------------------------------------------------------------------------------------- named pipe agent
    void missingAgentIsReportedNotCrashed() {
        auto c = ag::connectAgent({ag::AgentKind::Pipe, R"(\\.\pipe\securet-no-such-agent-7731)"});
        QVERIFY(std::holds_alternative<std::string>(c));
        QVERIFY(std::get<std::string>(c).find("not running") != std::string::npos);
    }

    void listsIdentitiesAndSigns() {
        agenttest::FakeAgent a;
        QVERIFY(startAgent(a, "normal"));
        auto conn = connect(a);
        QVERIFY(conn);
        auto r = conn->transact(identitiesRequest(), 5s, {});
        QVERIFY2(r.ok, r.error.c_str());
        const auto ids = ag::parseIdentities(r.body);
        QVERIFY(ids && ids->size() == 1);
        QCOMPARE(QString::fromStdString((*ids)[0].keyType()), QString("ssh-ed25519"));
        // Same connection, second request: a signature over arbitrary session data.
        auto s = conn->transact(signRequest((*ids)[0].keyBlob, "session-id-and-userauth-request"), 5s, {});
        QVERIFY2(s.ok, s.error.c_str());
        QCOMPARE(static_cast<int>(static_cast<unsigned char>(s.body[0])), static_cast<int>(ag::kSignResponse));
        QVERIFY(s.body.size() > 64 + 20);  // string(string "ssh-ed25519", string 64-byte signature)
        QCOMPARE(a.requests(), (std::vector<int>{11, 13}));
    }

    void refusalIsAFailureReplyNotAnError() {
        agenttest::FakeAgent a;
        QVERIFY(startAgent(a, "refuse-sign"));
        auto conn = connect(a);
        QVERIFY(conn);
        const auto ids = ag::parseIdentities(conn->transact(identitiesRequest(), 5s, {}).body);
        QVERIFY(ids && !ids->empty());
        auto s = conn->transact(signRequest((*ids)[0].keyBlob, "data"), 5s, {});
        QVERIFY(s.ok);
        QCOMPARE(static_cast<int>(s.body[0]), static_cast<int>(ag::kFailure));
        QVERIFY(conn->transact(identitiesRequest(), 5s, {}).ok);  // the connection stays usable
    }

    void slowAgentIsBoundedByTheTimeoutAndByStop() {
        agenttest::FakeAgent a;
        QVERIFY(startAgent(a, "slow:4000"));
        auto conn = connect(a);
        QVERIFY(conn);
        QElapsedTimer t;
        t.start();
        auto r = conn->transact(identitiesRequest(), 800ms, {});
        const qint64 ms = t.elapsed();
        QVERIFY(!r.ok);
        QVERIFY(r.connectionLost);
        QVERIFY2(r.error.find("in time") != std::string::npos, r.error.c_str());
        QVERIFY2(ms >= 700 && ms < 2500, qPrintable(QString::number(ms)));
        // A stop request ends the wait early.
        auto conn2 = connect(a);
        QVERIFY(conn2);
        std::stop_source stop;
        std::thread stopper([&] {
            std::this_thread::sleep_for(300ms);
            stop.request_stop();
        });
        t.restart();
        auto r2 = conn2->transact(identitiesRequest(), 10s, stop.get_token());
        stopper.join();
        QVERIFY(!r2.ok);
        QVERIFY2(t.elapsed() < 2000, qPrintable(QString::number(t.elapsed())));
        qInfo() << "timeout after" << ms << "ms; stop after" << t.elapsed() << "ms";
    }

    void disconnectMidRequestIsAnError() {
        agenttest::FakeAgent a;
        QVERIFY(startAgent(a, "disconnect"));
        auto conn = connect(a);
        QVERIFY(conn);
        auto r = conn->transact(identitiesRequest(), 5s, {});
        QVERIFY(!r.ok);
        QVERIFY(r.connectionLost);
        QVERIFY(!conn->transact(identitiesRequest(), 1s, {}).ok);  // the broken connection is not reused
    }

    void malformedReplyLengthIsRejected() {
        agenttest::FakeAgent a;
        QVERIFY(startAgent(a, "garbage"));
        auto conn = connect(a);
        QVERIFY(conn);
        auto r = conn->transact(identitiesRequest(), 5s, {});
        QVERIFY(!r.ok);
        QVERIFY2(r.error.find("malformed") != std::string::npos, r.error.c_str());
    }

    // ------------------------------------------------------------------------------------------------ Pageant
    void pageantTransportUsesWmCopyData() {
        if (FindWindowW(L"Pageant", L"Pageant") != nullptr) QSKIP("a real Pageant is running; not replacing it");
        QVERIFY(std::holds_alternative<std::string>(ag::connectAgent({ag::AgentKind::Pageant, {}})));  // none yet
        FakePageant fake;
        auto c = ag::connectAgent({ag::AgentKind::Pageant, {}});
        QVERIFY(std::holds_alternative<std::unique_ptr<ag::AgentConnection>>(c));
        auto& conn = std::get<std::unique_ptr<ag::AgentConnection>>(c);
        QCOMPARE(QString(conn->name()), QString("Pageant"));
        auto r = conn->transact(identitiesRequest(), 5s, {});
        QVERIFY2(r.ok, r.error.c_str());
        QVERIFY(ag::parseIdentities(r.body).has_value());
        QCOMPARE(fake.requests.load(), 1);
        QCOMPARE(fake.lastType.load(), 11);
        auto big = conn->transact(std::string(9000, '\x0d'), 5s, {});
        QVERIFY(!big.ok);  // larger than Pageant's 8 KiB exchange buffer: refused locally
        QCOMPARE(fake.requests.load(), 1);
    }

    // ------------------------------------------------------------------------------------------------- bridge
    void bridgeServesLibsshAndRefusesEverythingButListAndSign() {
        agenttest::FakeAgent a;
        QVERIFY(startAgent(a, "normal"));
        auto started = ag::AgentBridge::start(pipeSource(a), 5s);
        QVERIFY(std::holds_alternative<std::unique_ptr<ag::AgentBridge>>(started));
        auto bridge = std::move(std::get<std::unique_ptr<ag::AgentBridge>>(started));
        const SOCKET s = static_cast<SOCKET>(bridge->releaseLibsshSocket());
        auto roundTrip = [&](const std::string& body) -> std::string {
            const std::string f = ag::frame(body);
            if (::send(s, f.data(), static_cast<int>(f.size()), 0) != static_cast<int>(f.size())) return {};
            char head[4];
            int got = 0;
            while (got < 4) {
                const int n = ::recv(s, head + got, 4 - got, 0);
                if (n <= 0) return {};
                got += n;
            }
            const std::uint32_t n = (std::uint32_t(static_cast<unsigned char>(head[0])) << 24) | (std::uint32_t(static_cast<unsigned char>(head[1])) << 16) |
                                    (std::uint32_t(static_cast<unsigned char>(head[2])) << 8) | std::uint32_t(static_cast<unsigned char>(head[3]));
            std::string out(n, '\0');
            got = 0;
            while (got < static_cast<int>(n)) {
                const int k = ::recv(s, out.data() + got, static_cast<int>(n) - got, 0);
                if (k <= 0) return {};
                got += k;
            }
            return out;
        };
        const std::string ids = roundTrip(identitiesRequest());
        QVERIFY(ag::parseIdentities(ids).has_value());
        // REMOVE_ALL_IDENTITIES (19), ADD_IDENTITY (17), LOCK (22), EXTENSION (27): answered here, never forwarded.
        for (int t : {19, 17, 22, 27}) {
            const std::string reply = roundTrip(std::string(1, static_cast<char>(t)) + "xyz");
            QCOMPARE(reply, std::string(1, '\x05'));
        }
        QCOMPARE(a.requests(), (std::vector<int>{11}));
        QCOMPARE(bridge->requestsServed(), std::uint64_t(1));
        QCOMPARE(bridge->requestsRefused(), std::uint64_t(4));
        closesocket(s);
        bridge.reset();  // joins promptly
    }

    void bridgeReportsAMissingAgentBeforeLibsshIsInvolved() {
        auto started = ag::AgentBridge::start({ag::AgentKind::Pipe, R"(\\.\pipe\securet-no-such-agent-7732)"}, 1s);
        QVERIFY(std::holds_alternative<std::string>(started));
    }
};

QTEST_MAIN(TestAgent)
#include "test_agent.moc"
