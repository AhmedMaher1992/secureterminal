#include "platform/windows/ConPtySession.h"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
#include <random>
#include <thread>

#include "common/Logger.h"
#include "platform/windows/ConPtyApi.h"
#include "platform/windows/WinHandle.h"

namespace st::platform::win {

namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr DWORD kReadBufferBytes = 64 * 1024;
constexpr DWORD kPipeBufferBytes = 64 * 1024;
constexpr std::size_t kMaxQueuedInput = 16u << 20;
constexpr auto kGracefulStopTimeout = 2000ms;   // after ClosePseudoConsole, before killing the tree
constexpr auto kNoEofAfterCloseTimeout = 2000ms;
constexpr auto kCloserHangTimeout = 8000ms;

struct CloserState {
    std::atomic<bool> done{false};
};

// Creates one direction of overlapped-capable pipe. `ours` is the end the
// application keeps (overlapped); `theirs` is the end handed to the
// pseudoconsole (synchronous, as conhost expects). Neither is inheritable.
std::optional<WinError> createPipe(bool weRead, WinHandle& ours, WinHandle& theirs) {
    static std::atomic<unsigned> counter{0};
    std::random_device rd;
    wchar_t name[192];
    std::swprintf(name, std::size(name), L"\\\\.\\pipe\\SecureTerminal.conpty.%lu.%u.%08x%08x%08x%08x", ::GetCurrentProcessId(),
                  counter.fetch_add(1), rd(), rd(), rd(), rd());

    WinHandle server(::CreateNamedPipeW(name, (weRead ? PIPE_ACCESS_INBOUND : PIPE_ACCESS_OUTBOUND) | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, kPipeBufferBytes,
                                        kPipeBufferBytes, 0, nullptr));
    if (!server) {
        return makeWinErrorFromLastError("CreateNamedPipeW");
    }
    WinHandle client(::CreateFileW(name, weRead ? GENERIC_WRITE : GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!client) {
        return makeWinErrorFromLastError("CreateFileW(pipe client)");
    }
    WinHandle event(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
    OVERLAPPED ov{};
    ov.hEvent = event.get();
    if (!::ConnectNamedPipe(server.get(), &ov)) {
        const DWORD e = ::GetLastError();
        if (e == ERROR_IO_PENDING) {
            DWORD ignored = 0;
            if (!::GetOverlappedResult(server.get(), &ov, &ignored, TRUE)) {
                return makeWinErrorFromLastError("ConnectNamedPipe");
            }
        } else if (e != ERROR_PIPE_CONNECTED) {
            return makeWinError("ConnectNamedPipe", e);
        }
    }
    ours = std::move(server);
    theirs = std::move(client);
    return std::nullopt;
}

}  // namespace

struct ConPtySession::Impl {
    ConPtyOptions options;
    ConPtyCallbacks callbacks;
    const ConPtyApi* api = nullptr;

    std::atomic<State> state{State::Idle};
    std::thread thread;

    WinHandle wakeEvent;
    WinHandle outRead;
    WinHandle inWrite;
    WinHandle process;
    WinHandle job;

    std::mutex pcMutex;  // guards hpc and the pending size; serializes resize against close
    HPCON hpc = nullptr;
    short cols = 80;
    short rows = 24;

    std::mutex inMutex;
    std::deque<std::vector<char>> inQueue;
    std::size_t inBytes = 0;

    std::atomic<bool> readPaused{false};
    std::atomic<bool> stopRequested{false};
    std::atomic<bool> killRequested{false};
    std::atomic<unsigned long> pid{0};
    std::atomic<unsigned long> exitCode{0};
    std::atomic<bool> passthrough{false};

    std::mutex doneMutex;
    std::condition_variable doneCv;
    bool done = false;

    void run();
    std::optional<WinError> setup();
    void ioLoop();
    void closeHpc() noexcept;
    void terminateTree() noexcept;
    void report(const WinError& e);
    void markDone();
};

void ConPtySession::Impl::report(const WinError& e) {
    ST_ERROR("conpty", "{}", e.describe());
    if (callbacks.onIoError) {
        callbacks.onIoError(e);
    }
}

void ConPtySession::Impl::closeHpc() noexcept {
    HPCON h = nullptr;
    {
        std::lock_guard lock(pcMutex);
        h = hpc;
        hpc = nullptr;
    }
    if (h != nullptr && api != nullptr) {
        api->close(h);  // may block until output is drained on older Windows; never called on the GUI thread
        ST_INFO("conpty", "pseudoconsole closed");
    }
}

void ConPtySession::Impl::terminateTree() noexcept {
    if (job) {
        ::TerminateJobObject(job.get(), 1);
    } else if (process) {
        ::TerminateProcess(process.get(), 1);
    }
}

void ConPtySession::Impl::markDone() {
    {
        std::lock_guard lock(doneMutex);
        done = true;
    }
    doneCv.notify_all();
}

std::optional<WinError> ConPtySession::Impl::setup() {
    api = ConPtyApi::get();
    if (api == nullptr) {
        return WinError{"CreatePseudoConsole", ERROR_CALL_NOT_IMPLEMENTED,
                        "the Pseudoconsole API is not available; Windows 10 version 1809 or later is required"};
    }

    const DWORD exeAttr = ::GetFileAttributesW(options.applicationName.c_str());
    if (exeAttr == INVALID_FILE_ATTRIBUTES || (exeAttr & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return makeWinError("Locate executable '" + wideToUtf8(options.applicationName) + "'",
                            exeAttr == INVALID_FILE_ATTRIBUTES ? ::GetLastError() : ERROR_FILE_NOT_FOUND);
    }
    if (!options.workingDirectory.empty()) {
        const DWORD dirAttr = ::GetFileAttributesW(options.workingDirectory.c_str());
        if (dirAttr == INVALID_FILE_ATTRIBUTES || (dirAttr & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            return makeWinError("Validate working directory '" + wideToUtf8(options.workingDirectory) + "'",
                                dirAttr == INVALID_FILE_ATTRIBUTES ? ::GetLastError() : ERROR_DIRECTORY);
        }
    }

    // input:  we write inWrite -> conhost reads inRead
    // output: conhost writes outWrite -> we read outRead
    const auto t0 = Clock::now();
    const auto ms = [&] { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - t0).count(); };
    WinHandle inRead;
    WinHandle outWrite;
    if (auto e = createPipe(false, inWrite, inRead)) {
        return e;
    }
    if (auto e = createPipe(true, outRead, outWrite)) {
        return e;
    }
    ST_DEBUG("conpty", "pipes created after {} ms", ms());

    COORD size{};
    {
        std::lock_guard lock(pcMutex);
        size.X = cols;
        size.Y = rows;
    }
    HPCON created = nullptr;
    constexpr DWORD kPassthroughMode = 0x8;  // PSEUDOCONSOLE_PASSTHROUGH_MODE (Windows 11)
    HRESULT hr = E_FAIL;
    if (options.preferPassthrough) {
        hr = api->create(size, inRead.get(), outWrite.get(), kPassthroughMode, &created);
        if (SUCCEEDED(hr)) {
            passthrough = true;
        } else {
            ST_INFO("conpty", "passthrough mode unavailable ({}); using the default mode", makeWinErrorFromHresult("CreatePseudoConsole", hr).describe());
            created = nullptr;
        }
    }
    if (!passthrough) {
        hr = api->create(size, inRead.get(), outWrite.get(), 0, &created);
    }
    if (FAILED(hr)) {
        return makeWinErrorFromHresult("CreatePseudoConsole", hr);
    }
    ST_DEBUG("conpty", "CreatePseudoConsole returned after {} ms", ms());
    {
        std::lock_guard lock(pcMutex);
        hpc = created;
    }
    // The pseudoconsole duplicated the handles it needs. Keeping our copies of
    // these two ends open would prevent EOF from ever being observed.
    inRead.reset();
    outWrite.reset();
    ST_INFO("conpty", "pseudoconsole created ({}x{}, {} mode)", size.X, size.Y, passthrough ? "passthrough" : "default");

    // Kill-on-close job: the whole process tree dies with the application.
    job.reset(::CreateJobObjectW(nullptr, nullptr));
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!::SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &info, sizeof(info))) {
            ST_WARN("conpty", "{}", makeWinErrorFromLastError("SetInformationJobObject").describe());
            job.reset();
        }
    } else {
        ST_WARN("conpty", "{}", makeWinErrorFromLastError("CreateJobObjectW").describe());
    }

    SIZE_T attrBytes = 0;
    ::InitializeProcThreadAttributeList(nullptr, 2, 0, &attrBytes);
    std::vector<char> attrBuffer(attrBytes);
    auto* attrList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuffer.data());
    if (!::InitializeProcThreadAttributeList(attrList, 2, 0, &attrBytes)) {
        auto e = makeWinErrorFromLastError("InitializeProcThreadAttributeList");
        closeHpc();
        return e;
    }
    struct AttrGuard {
        LPPROC_THREAD_ATTRIBUTE_LIST list;
        ~AttrGuard() { ::DeleteProcThreadAttributeList(list); }
    } attrGuard{attrList};

    if (!::UpdateProcThreadAttribute(attrList, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, created, sizeof(HPCON), nullptr, nullptr)) {
        auto e = makeWinErrorFromLastError("UpdateProcThreadAttribute(PSEUDOCONSOLE)");
        closeHpc();
        return e;
    }
    HANDLE jobHandle = job.get();
    bool assignAfter = false;
    if (job) {
        // Atomic assignment at creation: no window in which the child runs outside the job.
        if (!::UpdateProcThreadAttribute(attrList, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST, &jobHandle, sizeof(HANDLE), nullptr, nullptr)) {
            assignAfter = true;
        }
    }

    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.lpAttributeList = attrList;
    // Standard handles are explicitly null so the child takes them from the
    // pseudoconsole. Without this, a parent whose own stdin/stdout are redirected
    // (scripts, CI, some launchers) leaks those streams into the child instead.
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;

    std::wstring commandLine = options.commandLine;  // CreateProcessW may modify the buffer
    commandLine.push_back(L'\0');

    // "Ignore Ctrl+C" (RTL_USER_PROCESS_PARAMETERS.ConsoleFlags, set by SetConsoleCtrlHandler(nullptr, TRUE) or by a
    // parent that used CREATE_NEW_PROCESS_GROUP, as Git Bash/MSYS does for native programs) is inherited by every
    // child process, including a shell on a pseudoconsole. The shell and everything it starts would then ignore the
    // CTRL_C_EVENT ConPTY raises for 0x03, so Ctrl+C typed into the terminal interrupted nothing. Restore default
    // Ctrl+C processing before creating the child. This changes the state of this process too, which is intended:
    // the GUI has no console, and a console host (tests) gets the standard behaviour. Process-wide and idempotent, so
    // concurrent session starts need no lock.
    if (!::SetConsoleCtrlHandler(nullptr, FALSE)) {
        ST_WARN("conpty", "{}", makeWinErrorFromLastError("SetConsoleCtrlHandler(nullptr, FALSE)").describe());
    }

    PROCESS_INFORMATION pi{};
    // bInheritHandles = FALSE: the child inherits none of our handles. The
    // pseudoconsole reaches it through the attribute, not through inheritance.
    const BOOL ok = ::CreateProcessW(options.applicationName.c_str(), commandLine.data(), nullptr, nullptr, FALSE,
                                     EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
                                     options.environment.empty() ? nullptr : options.environment.data(),
                                     options.workingDirectory.empty() ? nullptr : options.workingDirectory.c_str(), &startup.StartupInfo, &pi);
    if (!ok) {
        auto e = makeWinErrorFromLastError("CreateProcessW('" + wideToUtf8(options.applicationName) + "')");
        closeHpc();
        return e;
    }
    WinHandle threadHandle(pi.hThread);
    process.reset(pi.hProcess);
    pid = pi.dwProcessId;
    if (assignAfter && !::AssignProcessToJobObject(job.get(), process.get())) {
        ST_WARN("conpty", "{}", makeWinErrorFromLastError("AssignProcessToJobObject").describe());
        job.reset();
    }
    ST_INFO("conpty", "shell started (pid {}, {}) after {} ms", pi.dwProcessId, job ? "in kill-on-close job" : "no job", ms());
    return std::nullopt;
}

void ConPtySession::Impl::run() {
    if (auto err = setup()) {
        ST_ERROR("conpty", "start failed: {}", err->describe());
        state = State::Failed;
        if (callbacks.onStartFailed) {
            callbacks.onStartFailed(*err);
        }
        markDone();
        return;
    }
    state = State::Running;
    if (callbacks.onStarted) {
        callbacks.onStarted(pid);
    }
    ioLoop();
}

void ConPtySession::Impl::ioLoop() {
    WinHandle readEv(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
    WinHandle writeEv(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
    OVERLAPPED rov{};
    OVERLAPPED wov{};
    rov.hEvent = readEv.get();
    wov.hEvent = writeEv.get();
    std::vector<char> rbuf(kReadBufferBytes);
    std::vector<char> wbuf;
    std::size_t woff = 0;

    bool rPend = false;
    bool wPend = false;
    bool eof = false;
    bool exited = false;
    bool inputBroken = false;
    bool killApplied = false;
    bool stopStarted = false;
    unsigned long code = 0;
    Clock::time_point exitAt{};
    Clock::time_point stopAt{};
    Clock::time_point closerDoneAt{};
    std::shared_ptr<CloserState> closer;
    std::thread closerThread;

    const auto discarding = [&] { return stopRequested.load() || killRequested.load(); };
    const auto startCloser = [&] {
        if (!closer) {
            closer = std::make_shared<CloserState>();
            // ClosePseudoConsole can block until the output pipe is drained on some
            // Windows versions, so it runs on its own thread while this one keeps reading.
            closerThread = std::thread([this, c = closer] {
                closeHpc();
                c->done = true;
            });
        }
    };
    const auto deliver = [&](DWORD n) {
        if (n > 0 && !discarding() && callbacks.onOutput) {
            callbacks.onOutput(rbuf.data(), n);
        }
    };
    const auto readFailed = [&](DWORD e) {
        eof = true;
        if (e != ERROR_BROKEN_PIPE && e != ERROR_OPERATION_ABORTED && e != ERROR_PIPE_NOT_CONNECTED && !discarding()) {
            report(makeWinError("ReadFile(pseudoconsole output)", e));
        }
    };
    const auto writeFailed = [&](DWORD e) {
        inputBroken = true;
        {
            std::lock_guard lock(inMutex);
            inQueue.clear();
            inBytes = 0;
        }
        if (e != ERROR_BROKEN_PIPE && e != ERROR_NO_DATA && !discarding()) {
            report(makeWinError("WriteFile(pseudoconsole input)", e));
        }
    };

    for (;;) {
        const auto now = Clock::now();
        if (killRequested.load() && !killApplied) {
            killApplied = true;
            terminateTree();
        }
        if (stopRequested.load() && !stopStarted) {
            stopStarted = true;
            stopAt = now;
            state = State::Stopping;
            ST_INFO("conpty", "stopping: closing pseudoconsole");
            startCloser();
        }

        // Output: keep a read outstanding unless backpressure says otherwise.
        while (!rPend && !eof && (!readPaused.load() || discarding())) {
            ::ResetEvent(readEv.get());
            DWORD got = 0;
            if (::ReadFile(outRead.get(), rbuf.data(), static_cast<DWORD>(rbuf.size()), &got, &rov)) {
                deliver(got);
                continue;
            }
            const DWORD e = ::GetLastError();
            if (e == ERROR_IO_PENDING) {
                rPend = true;
            } else {
                readFailed(e);
            }
        }

        // Input: queued bytes are written without ever blocking this thread.
        while (!wPend && !inputBroken) {
            if (woff >= wbuf.size()) {
                std::lock_guard lock(inMutex);
                if (inQueue.empty()) {
                    break;
                }
                wbuf = std::move(inQueue.front());
                inQueue.pop_front();
                inBytes -= wbuf.size();
                woff = 0;
                if (wbuf.empty()) {
                    continue;
                }
            }
            ::ResetEvent(writeEv.get());
            DWORD wrote = 0;
            if (::WriteFile(inWrite.get(), wbuf.data() + woff, static_cast<DWORD>(wbuf.size() - woff), &wrote, &wov)) {
                woff += wrote;
                continue;
            }
            const DWORD e = ::GetLastError();
            if (e == ERROR_IO_PENDING) {
                wPend = true;
            } else {
                writeFailed(e);
            }
        }

        // Termination conditions.
        if (exited) {
            const bool closerDone = closer && closer->done.load();
            if (closerDone && closerDoneAt == Clock::time_point{}) {
                closerDoneAt = now;
            }
            if (eof && closerDone) {
                break;
            }
            const bool paused = readPaused.load() && !discarding();
            if (!paused) {
                if (closerDone && now - closerDoneAt > kNoEofAfterCloseTimeout) {
                    break;
                }
                if (now - exitAt > kCloserHangTimeout) {
                    ST_WARN("conpty", "pseudoconsole close did not complete; abandoning drain");
                    break;
                }
            }
        } else if (eof && !killApplied) {
            // Output ended while the process is still alive: the console host is gone.
            killApplied = true;
            terminateTree();
        }
        if (stopStarted && !exited && !killApplied && now - stopAt > kGracefulStopTimeout) {
            ST_WARN("conpty", "shell did not exit after pseudoconsole close; terminating process tree");
            killApplied = true;
            terminateTree();
        }

        HANDLE handles[4];
        DWORD count = 0;
        handles[count++] = wakeEvent.get();
        if (!exited) {
            handles[count++] = process.get();
        }
        if (rPend) {
            handles[count++] = readEv.get();
        }
        if (wPend) {
            handles[count++] = writeEv.get();
        }
        const bool polling = exited || stopStarted || eof || killApplied;
        const DWORD waited = ::WaitForMultipleObjects(count, handles, FALSE, polling ? 25 : INFINITE);
        if (waited == WAIT_FAILED) {
            report(makeWinErrorFromLastError("WaitForMultipleObjects"));
            break;
        }

        if (!exited && ::WaitForSingleObject(process.get(), 0) == WAIT_OBJECT_0) {
            DWORD c = 0;
            ::GetExitCodeProcess(process.get(), &c);
            code = c;
            exited = true;
            exitAt = Clock::now();
            ST_INFO("conpty", "shell exited (code {})", code);
            startCloser();  // makes the console host flush its final output and close the pipe
        }
        if (rPend && ::WaitForSingleObject(readEv.get(), 0) == WAIT_OBJECT_0) {
            DWORD got = 0;
            if (::GetOverlappedResult(outRead.get(), &rov, &got, FALSE)) {
                rPend = false;
                deliver(got);
            } else if (const DWORD e = ::GetLastError(); e != ERROR_IO_INCOMPLETE) {
                rPend = false;
                readFailed(e);
            }
        }
        if (wPend && ::WaitForSingleObject(writeEv.get(), 0) == WAIT_OBJECT_0) {
            DWORD wrote = 0;
            if (::GetOverlappedResult(inWrite.get(), &wov, &wrote, FALSE)) {
                wPend = false;
                woff += wrote;
            } else if (const DWORD e = ::GetLastError(); e != ERROR_IO_INCOMPLETE) {
                wPend = false;
                writeFailed(e);
            }
        }
    }

    // Overlapped operations must complete (or be cancelled) before their buffers go away.
    DWORD ignored = 0;
    if (rPend) {
        ::CancelIoEx(outRead.get(), &rov);
        ::GetOverlappedResult(outRead.get(), &rov, &ignored, TRUE);
    }
    if (wPend) {
        ::CancelIoEx(inWrite.get(), &wov);
        ::GetOverlappedResult(inWrite.get(), &wov, &ignored, TRUE);
    }
    if (!exited) {
        terminateTree();
        ::WaitForSingleObject(process.get(), 3000);
        DWORD c = 0;
        if (::GetExitCodeProcess(process.get(), &c) && c != STILL_ACTIVE) {
            code = c;
        }
    }
    if (closerThread.joinable()) {
        if (closer->done.load()) {
            closerThread.join();
        } else {
            closerThread.detach();  // owns only the pseudoconsole handle and its shared state
        }
    }
    closeHpc();  // no-op when the closer already took it

    exitCode = code;
    state = State::Finished;
    ST_INFO("conpty", "session finished (exit code {})", code);
    if (callbacks.onFinished) {
        callbacks.onFinished(code);
    }
    markDone();
}

// ----------------------------------------------------------------- public API

ConPtySession::ConPtySession() : m_impl(std::make_unique<Impl>()) {}

ConPtySession::~ConPtySession() {
    kill();
    if (m_impl->thread.joinable()) {
        m_impl->thread.join();
    }
    m_impl->closeHpc();
}

bool ConPtySession::isSupported() noexcept { return ConPtyApi::get() != nullptr; }

void ConPtySession::start(ConPtyOptions options, ConPtyCallbacks callbacks) {
    Impl& i = *m_impl;
    if (i.state.load() != State::Idle) {
        return;
    }
    i.options = std::move(options);
    i.callbacks = std::move(callbacks);
    i.cols = std::max<short>(i.options.columns, 1);
    i.rows = std::max(i.options.rows, kMinConsoleRows);
    i.wakeEvent.reset(::CreateEventW(nullptr, FALSE, FALSE, nullptr));
    i.state = State::Starting;
    i.thread = std::thread([&i] { i.run(); });
}

bool ConPtySession::write(const char* data, std::size_t size) {
    Impl& i = *m_impl;
    const State s = i.state.load();
    if ((s != State::Starting && s != State::Running) || i.stopRequested.load()) {
        return false;
    }
    {
        std::lock_guard lock(i.inMutex);
        if (i.inBytes + size > kMaxQueuedInput) {
            return false;
        }
        i.inQueue.emplace_back(data, data + size);
        i.inBytes += size;
    }
    ::SetEvent(i.wakeEvent.get());
    return true;
}

std::size_t ConPtySession::pendingInput() const {
    std::lock_guard lock(m_impl->inMutex);
    return m_impl->inBytes;
}

std::size_t ConPtySession::discardPendingInput() {
    std::lock_guard lock(m_impl->inMutex);
    const std::size_t n = m_impl->inBytes;
    for (auto& piece : m_impl->inQueue) ::SecureZeroMemory(piece.data(), piece.size());
    m_impl->inQueue.clear();
    m_impl->inBytes = 0;
    return n;
}

std::optional<WinError> ConPtySession::resize(short columns, short rows) {
    Impl& i = *m_impl;
    if (columns < 1 || rows < 1) {
        return WinError{"ResizePseudoConsole", ERROR_INVALID_PARAMETER, "terminal dimensions must be at least 1x1"};
    }
    rows = std::max(rows, kMinConsoleRows);
    std::lock_guard lock(i.pcMutex);
    i.cols = columns;
    i.rows = rows;
    if (i.hpc == nullptr) {
        return std::nullopt;  // not created yet (applied at creation) or already closed
    }
    const HRESULT hr = ConPtyApi::get()->resize(i.hpc, COORD{columns, rows});
    if (FAILED(hr)) {
        return makeWinErrorFromHresult("ResizePseudoConsole", hr);
    }
    ST_DEBUG("conpty", "resized to {}x{}", columns, rows);
    return std::nullopt;
}

void ConPtySession::setReadPaused(bool paused) {
    m_impl->readPaused = paused;
    if (!paused && m_impl->wakeEvent) {
        ::SetEvent(m_impl->wakeEvent.get());
    }
}

void ConPtySession::requestStop() {
    m_impl->stopRequested = true;
    if (m_impl->wakeEvent) {
        ::SetEvent(m_impl->wakeEvent.get());
    }
}

void ConPtySession::kill() {
    m_impl->killRequested = true;
    if (m_impl->wakeEvent) {
        ::SetEvent(m_impl->wakeEvent.get());
    }
}

bool ConPtySession::waitForFinished(unsigned milliseconds) {
    std::unique_lock lock(m_impl->doneMutex);
    return m_impl->doneCv.wait_for(lock, std::chrono::milliseconds(milliseconds), [this] { return m_impl->done; });
}

ConPtySession::State ConPtySession::state() const noexcept { return m_impl->state.load(); }
unsigned long ConPtySession::processId() const noexcept { return m_impl->pid.load(); }
unsigned long ConPtySession::exitCode() const noexcept { return m_impl->exitCode.load(); }
bool ConPtySession::passthroughActive() const noexcept { return m_impl->passthrough.load(); }
bool ConPtySession::isRunning() const noexcept {
    const State s = m_impl->state.load();
    return s == State::Starting || s == State::Running || s == State::Stopping;
}

}  // namespace st::platform::win
