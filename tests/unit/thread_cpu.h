#pragma once
// How long this thread has computed, for tests with a time limit: a slow step with little computing in it was waiting (for
// the disk, a lock, or a processor on a busy machine), one full of computing is work of ours.
#include <windows.h>

#include <cstdint>

namespace testcpu {

/// Processor time of the calling thread in milliseconds. Windows counts it in steps of about 16 ms.
inline std::int64_t threadMs() {
    FILETIME created{}, ended{}, kernel{}, user{};
    if (!GetThreadTimes(GetCurrentThread(), &created, &ended, &kernel, &user)) return -1;
    const auto of = [](const FILETIME& f) { return static_cast<std::int64_t>((static_cast<std::uint64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime) / 10000; };
    return of(kernel) + of(user);
}

}  // namespace testcpu
