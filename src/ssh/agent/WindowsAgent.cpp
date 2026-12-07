// Windows agent clients: the OpenSSH agent's named pipe (any pipe that speaks the agent protocol) and Pageant's
// WM_COPYDATA interface. Only this file knows about either; everything else sees AgentConnection.
#include "ssh/agent/WindowsAgent.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "common/Logger.h"
#include "ssh/agent/AgentProtocol.h"

namespace st::ssh::agent {

namespace {

constexpr const char* kLog = "agent";
using Clock = std::chrono::steady_clock;

std::wstring widen(std::string_view s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::uint32_t be32(const unsigned char* p) noexcept {
    return (std::uint32_t{p[0]} << 24) | (std::uint32_t{p[1]} << 16) | (std::uint32_t{p[2]} << 8) | std::uint32_t{p[3]};
}

struct Handle {
    HANDLE h = INVALID_HANDLE_VALUE;
    Handle() = default;
    explicit Handle(HANDLE x) : h(x) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() { reset(); }
    void reset() noexcept {
        if (h != INVALID_HANDLE_VALUE && h != nullptr) CloseHandle(h);
        h = INVALID_HANDLE_VALUE;
    }
    [[nodiscard]] bool valid() const noexcept { return h != INVALID_HANDLE_VALUE && h != nullptr; }
};

// ------------------------------------------------------------------------------------------ named pipe

class PipeAgent final : public AgentConnection {
public:
    PipeAgent(HANDLE pipe, const char* name) : m_pipe(pipe), m_name(name) { m_event.h = CreateEventW(nullptr, TRUE, FALSE, nullptr); }
    const char* name() const noexcept override { return m_name; }

    AgentReply transact(std::string_view request, std::chrono::milliseconds timeout, std::stop_token stop) override {
        AgentReply r;
        if (!m_pipe.valid() || !m_event.valid()) {
            r.error = "the agent connection is closed";
            r.connectionLost = true;
            return r;
        }
        const auto deadline = Clock::now() + timeout;
        const std::string out = frame(request);
        if (!io(true, const_cast<char*>(out.data()), out.size(), deadline, stop, r)) return r;
        unsigned char head[4];
        if (!io(false, reinterpret_cast<char*>(head), 4, deadline, stop, r)) return r;
        const std::uint32_t n = be32(head);
        if (n == 0 || n > kMaxMessage) {
            r.error = "the agent sent a malformed reply (length " + std::to_string(n) + ")";
            r.connectionLost = true;
            m_pipe.reset();
            return r;
        }
        r.body.resize(n);
        if (!io(false, r.body.data(), n, deadline, stop, r)) {
            r.body.clear();
            return r;
        }
        r.ok = true;
        return r;
    }

private:
    // One overlapped read or write of exactly `size` bytes, bounded by `deadline` and `stop`.
    bool io(bool write, char* data, std::size_t size, Clock::time_point deadline, const std::stop_token& stop, AgentReply& r) {
        std::size_t done = 0;
        while (done < size) {
            OVERLAPPED ov{};
            ResetEvent(m_event.h);
            ov.hEvent = m_event.h;
            DWORD n = 0;
            const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(size - done, 65536));
            const BOOL started = write ? WriteFile(m_pipe.h, data + done, chunk, nullptr, &ov)
                                       : ReadFile(m_pipe.h, data + done, chunk, nullptr, &ov);
            if (!started && GetLastError() != ERROR_IO_PENDING) {
                return fail(r, write ? "writing to the agent failed" : "the agent closed the connection");
            }
            for (;;) {
                const DWORD w = WaitForSingleObject(m_event.h, 50);
                if (w == WAIT_OBJECT_0) break;
                if (stop.stop_requested() || Clock::now() >= deadline) {
                    CancelIoEx(m_pipe.h, &ov);
                    GetOverlappedResult(m_pipe.h, &ov, &n, TRUE);
                    return fail(r, stop.stop_requested() ? "cancelled" : "the agent did not answer in time");
                }
            }
            if (!GetOverlappedResult(m_pipe.h, &ov, &n, FALSE) || n == 0) {
                return fail(r, write ? "writing to the agent failed" : "the agent closed the connection");
            }
            done += n;
        }
        return true;
    }
    bool fail(AgentReply& r, const char* what) {
        r.error = what;
        r.connectionLost = true;
        m_pipe.reset();  // a half-done exchange leaves the stream out of sync
        return false;
    }

    Handle m_pipe;
    Handle m_event;
    const char* m_name;
};

std::variant<std::unique_ptr<AgentConnection>, std::string> openPipe(const std::string& path, const char* name) {
    const std::wstring wpath = widen(path);
    for (int attempt = 0; attempt < 3; ++attempt) {
        // SECURITY_IDENTIFICATION: the pipe server may identify us but never act as us.
        HANDLE h = CreateFileW(wpath.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                               FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            DWORD mode = PIPE_READMODE_BYTE;
            SetNamedPipeHandleState(h, &mode, nullptr, nullptr);
            return std::unique_ptr<AgentConnection>(std::make_unique<PipeAgent>(h, name));
        }
        const DWORD e = GetLastError();
        if (e != ERROR_PIPE_BUSY) {
            return std::string(name) + (e == ERROR_FILE_NOT_FOUND ? " is not running" : " cannot be opened (error " + std::to_string(e) + ")");
        }
        WaitNamedPipeW(wpath.c_str(), 1000);
    }
    return std::string(name) + " is busy";
}

// ------------------------------------------------------------------------------------------------ Pageant

constexpr ULONG_PTR kAgentCopyDataId = 0x804e50ba;  // PuTTY's AGENT_COPYDATA_ID
constexpr std::size_t kPageantMax = 8192;           // PuTTY's AGENT_MAX_MSGLEN

class PageantAgent final : public AgentConnection {
public:
    const char* name() const noexcept override { return "Pageant"; }

    AgentReply transact(std::string_view request, std::chrono::milliseconds timeout, std::stop_token stop) override {
        AgentReply r;
        if (stop.stop_requested()) {
            r.error = "cancelled";
            return r;
        }
        const std::string out = frame(request);
        if (out.size() > kPageantMax) {
            r.error = "the request is too large for Pageant";
            return r;
        }
        HWND window = FindWindowW(L"Pageant", L"Pageant");
        if (window == nullptr) {
            r.error = "Pageant is not running";
            r.connectionLost = true;
            return r;
        }
        // The mapping is owned by the current user and readable only by them; Pageant checks the owner.
        static std::atomic<unsigned> counter{0};
        char mapName[64];
        std::snprintf(mapName, sizeof mapName, "SecureTerminalPageant%08lx%08x", GetCurrentThreadId(), counter.fetch_add(1));
        SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, FALSE};
        SECURITY_DESCRIPTOR own{};
        std::vector<unsigned char> tokenUser;
        if (!userDescriptor(own, tokenUser)) {
            r.error = "cannot build a security descriptor for Pageant";
            return r;
        }
        sa.lpSecurityDescriptor = &own;
        Handle mapping(CreateFileMappingA(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, static_cast<DWORD>(kPageantMax), mapName));
        if (!mapping.valid()) {
            r.error = "cannot create the Pageant exchange buffer";
            return r;
        }
        auto* view = static_cast<unsigned char*>(MapViewOfFile(mapping.h, FILE_MAP_WRITE, 0, 0, 0));
        if (view == nullptr) {
            r.error = "cannot map the Pageant exchange buffer";
            return r;
        }
        std::memcpy(view, out.data(), out.size());
        COPYDATASTRUCT cds{kAgentCopyDataId, static_cast<DWORD>(std::strlen(mapName) + 1), mapName};
        DWORD_PTR result = 0;
        const LRESULT sent = SendMessageTimeoutA(window, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&cds),
                                                 SMTO_BLOCK | SMTO_ABORTIFHUNG,
                                                 static_cast<UINT>(std::max<long long>(1, timeout.count())), &result);
        if (sent != 0 && result != 0) {
            const std::uint32_t n = be32(view);
            if (n > 0 && n + 4 <= kPageantMax) {
                r.body.assign(reinterpret_cast<const char*>(view) + 4, n);
                r.ok = true;
            } else {
                r.error = "Pageant sent a malformed reply";
            }
        } else {
            r.error = sent == 0 ? "Pageant did not answer in time" : "Pageant refused the request";
        }
        SecureZeroMemory(view, kPageantMax);
        UnmapViewOfFile(view);
        return r;
    }

private:
    // Owner = the current user; DACL = the current user only.
    static bool userDescriptor(SECURITY_DESCRIPTOR& sd, std::vector<unsigned char>& storage) {
        HANDLE token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
        DWORD size = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &size);
        storage.resize(size + 256);
        bool ok = GetTokenInformation(token, TokenUser, storage.data(), size, &size) != 0;
        CloseHandle(token);
        if (!ok) return false;
        PSID sid = reinterpret_cast<TOKEN_USER*>(storage.data())->User.Sid;
        const DWORD aclSize = sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) + GetLengthSid(sid);
        static thread_local std::vector<unsigned char> aclBuffer;
        aclBuffer.assign(aclSize, 0);
        auto* acl = reinterpret_cast<ACL*>(aclBuffer.data());
        return InitializeAcl(acl, aclSize, ACL_REVISION) && AddAccessAllowedAce(acl, ACL_REVISION, GENERIC_ALL, sid) &&
               InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION) && SetSecurityDescriptorOwner(&sd, sid, FALSE) &&
               SetSecurityDescriptorDacl(&sd, TRUE, acl, FALSE);
    }
};

}  // namespace

std::variant<std::unique_ptr<AgentConnection>, std::string> connectAgent(const AgentSource& source) {
    switch (source.kind) {
        case AgentKind::Pipe:
            if (!isValidAgentPipePath(source.pipePath)) return std::string("the agent pipe path is invalid");
            return openPipe(source.pipePath, "the configured agent");
        case AgentKind::OpenSsh: return openPipe(kOpenSshAgentPipe, "the Windows OpenSSH agent");
        case AgentKind::Pageant:
            if (FindWindowW(L"Pageant", L"Pageant") == nullptr) return std::string("Pageant is not running");
            return std::unique_ptr<AgentConnection>(std::make_unique<PageantAgent>());
        case AgentKind::Auto: {
            auto pipe = openPipe(kOpenSshAgentPipe, "the Windows OpenSSH agent");
            if (std::holds_alternative<std::unique_ptr<AgentConnection>>(pipe)) return pipe;
            if (FindWindowW(L"Pageant", L"Pageant") != nullptr) {
                return std::unique_ptr<AgentConnection>(std::make_unique<PageantAgent>());
            }
            return std::get<std::string>(pipe) + " and Pageant is not running";
        }
    }
    return std::string("unknown agent kind");
}

}  // namespace st::ssh::agent
