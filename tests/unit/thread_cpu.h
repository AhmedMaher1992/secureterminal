#pragma once
// How long this thread has computed, for tests with a time limit: a slow step with little computing in it was waiting (for
// the disk, a lock, or a processor on a busy machine), one full of computing is work of ours.
#include <windows.h>

#include <chrono>
#include <cstdint>
#include <intrin.h>

namespace testcpu {

/// Processor time of the calling thread in milliseconds. Windows counts it in steps of about 16 ms.
inline std::int64_t threadMs() {
    FILETIME created{}, ended{}, kernel{}, user{};
    if (!GetThreadTimes(GetCurrentThread(), &created, &ended, &kernel, &user)) return -1;
    const auto of = [](const FILETIME& f) { return static_cast<std::int64_t>((static_cast<std::uint64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime) / 10000; };
    return of(kernel) + of(user);
}

/// The same in microseconds and without the steps of 16 ms: Windows counts the processor cycles of every thread. They tick at
/// the rate of the time stamp counter, which is measured here against the clock while the test runs.
class ThreadClock {
public:
    ThreadClock() : m_stamp(__rdtsc()), m_time(std::chrono::steady_clock::now()) {}
    /// Cycles this thread has used so far.
    [[nodiscard]] static std::uint64_t cycles() {
        ULONG64 c = 0;
        QueryThreadCycleTime(GetCurrentThread(), &c);
        return c;
    }
    /// The longer this object has lived, the more exact (after 100 ms: better than 1 %).
    [[nodiscard]] double toMs(std::uint64_t cycles) const {
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - m_time).count();
        return static_cast<double>(cycles) * ms / static_cast<double>(__rdtsc() - m_stamp);
    }

private:
    std::uint64_t m_stamp;
    std::chrono::steady_clock::time_point m_time;
};

}  // namespace testcpu
