#pragma once
// A disk that takes its time, for tests: counts how often SQLite waits until data is physically stored (xSync), and can
// make every such wait longer. Phase 15: on one of GitHub's runners single waits took up to 634 ms.
//
// install() makes a copy of SQLite's own file layer the default one; only xSync differs. Call it before the database opens.
#include <sqlite3.h>
#include <windows.h>

#include <atomic>

namespace slowdisk {

inline std::atomic<int> g_waits{0};
inline std::atomic<int> g_delayMs{0};

namespace detail {
inline sqlite3_vfs g_vfs{};
inline sqlite3_vfs* g_original = nullptr;
inline sqlite3_io_methods g_methods{};
inline const sqlite3_io_methods* g_originalMethods = nullptr;

inline int sync(sqlite3_file* file, int flags) {
    ++g_waits;
    if (const int ms = g_delayMs.load(); ms > 0) Sleep(static_cast<DWORD>(ms));
    return g_originalMethods->xSync(file, flags);
}
inline int open(sqlite3_vfs* vfs, sqlite3_filename name, sqlite3_file* file, int flags, int* outFlags) {
    const int rc = g_original->xOpen(vfs, name, file, flags, outFlags);
    if (rc == SQLITE_OK && file->pMethods != nullptr) {
        if (g_originalMethods == nullptr) {
            g_originalMethods = file->pMethods;
            g_methods = *file->pMethods;
            g_methods.xSync = &sync;
        }
        if (file->pMethods == g_originalMethods) file->pMethods = &g_methods;
    }
    return rc;
}
}  // namespace detail

inline bool install() {
    if (detail::g_original != nullptr) return true;
    if (sqlite3_initialize() != SQLITE_OK) return false;
    detail::g_original = sqlite3_vfs_find(nullptr);
    if (detail::g_original == nullptr) return false;
    detail::g_vfs = *detail::g_original;
    detail::g_vfs.pNext = nullptr;
    detail::g_vfs.zName = "st-slow-disk";
    detail::g_vfs.xOpen = &detail::open;
    return sqlite3_vfs_register(&detail::g_vfs, 1) == SQLITE_OK;
}

/// Every wait takes `ms` longer until this object goes.
struct Delay {
    explicit Delay(int ms) { g_delayMs = ms; }
    ~Delay() { g_delayMs = 0; }
    Delay(const Delay&) = delete;
    Delay& operator=(const Delay&) = delete;
};

}  // namespace slowdisk
