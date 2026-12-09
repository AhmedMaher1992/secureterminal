#pragma once

#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace st::sessions {

enum class ErrorCode {
    NotFound,        // the object does not exist
    Validation,      // the data is invalid (see Error::issues)
    Duplicate,       // the name is already used in that folder
    Cycle,           // a folder would become its own ancestor
    InUse,           // e.g. the default profile cannot be deleted
    Credential,      // the secure credential store failed
    Storage,         // the database failed (see Error::message); nothing was changed
    Incompatible     // the database cannot be used by this version of the application
};

struct Issue {
    enum class Severity { Error, Warning };
    Severity severity = Severity::Error;
    std::string field;    // e.g. "ssh.host"
    std::string message;
};

struct Error {
    ErrorCode code = ErrorCode::Storage;
    std::string message;
    std::vector<Issue> issues;  // for Validation
};

/// Value or Error. Deliberately small: the application layer reports expected failures this way
/// and never lets storage exceptions reach the UI.
template <class T>
class Result {
public:
    Result(T value) : m_state(std::move(value)) {}  // NOLINT(google-explicit-constructor)
    Result(Error error) : m_state(std::move(error)) {}  // NOLINT(google-explicit-constructor)

    [[nodiscard]] bool ok() const noexcept { return std::holds_alternative<T>(m_state); }
    explicit operator bool() const noexcept { return ok(); }
    [[nodiscard]] T& value() & { return std::get<T>(m_state); }
    [[nodiscard]] const T& value() const& { return std::get<T>(m_state); }
    /// By value from a temporary: `for (auto& s : manager.listSessions().value())` then iterates a temporary whose
    /// lifetime the loop extends (a T&& into the dying Result dangled; found by ASan, Phase 10 part 7).
    [[nodiscard]] T value() && { return std::get<T>(std::move(m_state)); }
    [[nodiscard]] const Error& error() const { return std::get<Error>(m_state); }

private:
    std::variant<T, Error> m_state;
};

class Status {
public:
    Status() = default;
    Status(Error error) : m_error(std::move(error)) {}  // NOLINT(google-explicit-constructor)
    [[nodiscard]] bool ok() const noexcept { return !m_error.has_value(); }
    explicit operator bool() const noexcept { return ok(); }
    [[nodiscard]] const Error& error() const { return *m_error; }

private:
    std::optional<Error> m_error;
};

}  // namespace st::sessions
