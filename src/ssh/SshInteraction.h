#pragma once

#include <optional>
#include <stop_token>
#include <string>
#include <vector>

#include "security/HostKeyStore.h"
#include "security/SecureString.h"
#include "ssh/SshConfig.h"

namespace st::ssh {

// What the user is shown for an unknown or changed host key. `sha256` is computed from the
// key the server actually presented ("SHA256:<base64, no padding>", as ssh-keygen -lf prints it).
struct HostKeyPrompt {
    std::string host;
    std::uint16_t port = 22;
    std::string keyType;
    std::string sha256;
    std::string md5;  // legacy colon-separated form, for comparison with older tooling
    st::security::HostKeyMatch status = st::security::HostKeyMatch::Unknown;  // Unknown or Changed
    std::vector<std::string> storedFingerprints;  // SHA256 of the keys on record (Changed only)
};

enum class HostKeyDecision {
    Reject,
    AcceptOnce,        // continue without saving
    AcceptAndSave,     // add to the store (unknown host)
    ReplaceAndSave     // replace the stored key (changed host; only offered after an explicit warning)
};

struct KeyboardInteractivePrompt {
    std::string text;
    bool echo = false;
};

struct KeyboardInteractiveRequest {
    std::string name;
    std::string instruction;
    std::vector<KeyboardInteractivePrompt> prompts;
};

enum class PasswordReason { First, Retry };

/// How the SSH session obtains decisions and secrets without knowing about any UI.
///
/// Every method is called on the SSH worker thread and may block until the user
/// answers; implementations must return promptly (with a "cancelled" result) when
/// `stop` is requested. A nullopt/Reject result means the user cancelled.
class SshInteraction {
public:
    virtual ~SshInteraction() = default;

    virtual HostKeyDecision confirmHostKey(const HostKeyPrompt& prompt, std::stop_token stop) = 0;
    virtual std::optional<st::security::SecureString> password(const std::string& user, const std::string& host,
                                                               PasswordReason reason, std::stop_token stop) = 0;
    virtual std::optional<st::security::SecureString> passphrase(const std::string& keyPath, std::stop_token stop) = 0;
    // Secrets for the hops of a ProxyJump chain. By default they are asked like any other password, naming the hop's
    // user and host; an implementation can answer from per-hop credentials instead. hopIndex is 0-based.
    virtual std::optional<st::security::SecureString> hopPassword(const JumpHop& hop, std::size_t hopIndex, PasswordReason reason,
                                                                  std::stop_token stop) {
        (void)hopIndex;
        return password(hop.username, hop.host, reason, stop);
    }
    virtual std::optional<st::security::SecureString> hopPassphrase(const JumpHop& hop, std::size_t hopIndex,
                                                                    const std::string& keyPath, std::stop_token stop) {
        (void)hop;
        (void)hopIndex;
        return passphrase(keyPath, stop);
    }
    // One answer per prompt, in order.
    virtual std::optional<std::vector<st::security::SecureString>> keyboardInteractive(
        const KeyboardInteractiveRequest& request, std::stop_token stop) = 0;
};

}  // namespace st::ssh
