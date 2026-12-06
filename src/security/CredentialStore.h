#pragma once

#include <optional>
#include <string>
#include <vector>

#include "security/SecureString.h"

namespace st::security {

/// Identifies one secret, e.g. {"SecureTerminal", "<opaque credential reference>"}.
struct CredentialKey {
    std::string service;
    std::string account;
};

enum class CredentialStatus { Ok, NotFound, AccessDenied, Unavailable, InvalidArgument };

[[nodiscard]] const char* toString(CredentialStatus status) noexcept;

struct CredentialResult {
    CredentialStatus status = CredentialStatus::Ok;
    std::optional<SecureString> secret;  // set only by load() on success
};

struct CredentialListResult {
    CredentialStatus status = CredentialStatus::Ok;
    std::vector<std::string> accounts;
};

/// Platform-specific secure storage for passwords and key passphrases.
/// Implementations (Windows Credential Manager first) must never persist
/// secrets in SQLite or plaintext files, and must not log secret values.
/// Secrets cross this interface only as SecureString so they are wiped when released.
class CredentialStore {
public:
    virtual ~CredentialStore() = default;

    [[nodiscard]] virtual CredentialStatus store(const CredentialKey& key, const SecureString& secret) = 0;
    [[nodiscard]] virtual CredentialResult load(const CredentialKey& key) = 0;
    // Removing a secret that does not exist is not an error (NotFound is returned and callers may ignore it).
    [[nodiscard]] virtual CredentialStatus remove(const CredentialKey& key) = 0;
    // Accounts of every secret stored under `service`; used to find orphans.
    [[nodiscard]] virtual CredentialListResult listAccounts(const std::string& service) = 0;
};

}  // namespace st::security
