#pragma once
// Shared by the files that implement SessionManager (SessionManager.cpp, StartupRepository.cpp): how a storage exception
// becomes an Error. Not for anyone else.
#include <algorithm>
#include <cctype>
#include <string>

#include "common/Logger.h"
#include "sessions/SessionManager.h"
#include "storage/Database.h"

namespace st::sessions {

/// Compares like SQLite's NOCASE, which the unique indexes of names use: only ASCII letters ignore case.
[[nodiscard]] inline bool equalNoCase(const std::string& a, const std::string& b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](unsigned char x, unsigned char y) {
        const auto lower = [](unsigned char c) { return c >= 'A' && c <= 'Z' ? static_cast<unsigned char>(c + 32) : c; };
        return lower(x) == lower(y);
    });
}

[[nodiscard]] inline Error storageProblem(ErrorCode code, std::string message) { return Error{code, std::move(message), {}}; }

[[nodiscard]] inline Error fromStorage(const storage::StorageError& e) {
    switch (e.kind()) {
        case storage::ErrorKind::IncompatibleSchema:
        case storage::ErrorKind::Migration:
        case storage::ErrorKind::NotADatabase:
        case storage::ErrorKind::Corrupt: return storageProblem(ErrorCode::Incompatible, e.what());
        case storage::ErrorKind::Locked: return storageProblem(ErrorCode::Storage, std::string("the session database is locked by another process: ") + e.what());
        case storage::ErrorKind::ReadOnly: return storageProblem(ErrorCode::Storage, std::string("the session database is read-only: ") + e.what());
        case storage::ErrorKind::Constraint: return storageProblem(ErrorCode::Storage, std::string("the change violates a database constraint: ") + e.what());
        default: return storageProblem(ErrorCode::Storage, e.what());
    }
}

template <class F>
auto SessionManager::guarded(F&& f) -> decltype(f()) {
    try {
        return f();
    } catch (const storage::StorageError& e) {
        ST_ERROR("sessions", "storage error ({}): {}", storage::toString(e.kind()), e.what());
        return fromStorage(e);
    }
}

}  // namespace st::sessions
