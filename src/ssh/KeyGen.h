#pragma once

#include <string>
#include <variant>

#include "security/SecureString.h"

namespace st::ssh {

/// Key types the generator offers. Ed25519 is the default; RSA is for servers that do not accept Ed25519.
enum class KeyAlgorithm { Ed25519, Rsa3072, Rsa4096 };
[[nodiscard]] const char* displayName(KeyAlgorithm algorithm) noexcept;
/// OpenSSH's default file name for the type ("id_ed25519", "id_rsa").
[[nodiscard]] const char* defaultKeyFileName(KeyAlgorithm algorithm) noexcept;

struct KeyGenRequest {
    KeyAlgorithm algorithm = KeyAlgorithm::Ed25519;
    std::string comment;                    // put on the public key line; control characters are removed
    st::security::SecureString passphrase;  // empty = the private key is NOT encrypted (the UI asks first)
};

/// A freshly generated key pair, in memory only. The caller writes the files (platform::win::writeNewFile, user-only
/// for the private key). Nothing here is logged.
struct GeneratedKey {
    st::security::SecureString privateKey;  // OpenSSH format ("-----BEGIN OPENSSH PRIVATE KEY-----"), LF line endings
    std::string publicKey;                  // one line: "type base64 comment", no line ending
    std::string fingerprint;                // "SHA256:..." as ssh-keygen -l prints it
    bool encrypted = false;                 // the private key's container names a cipher (checked, not assumed)
};

/// Generates the key with libssh, exports the private key in OpenSSH format (encrypted with the passphrase when there is
/// one) and checks its own output before returning: the exported text is imported again with the passphrase and must
/// give the same public key, and with a passphrase the container must name a cipher. Slow for RSA 4096 (seconds):
/// call it on a worker thread, never on the GUI thread. On failure returns a sentence for the user.
[[nodiscard]] std::variant<GeneratedKey, std::string> generateKey(const KeyGenRequest& request);

}  // namespace st::ssh
