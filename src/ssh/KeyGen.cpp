#include "ssh/KeyGen.h"

#include <libssh/libssh.h>

#include <cstring>
#include <optional>

#include "ssh/AuthorizedKeys.h"
#include "ssh/SshConnection.h"

namespace st::ssh {

namespace {

struct KeyHolder {
    ssh_key key = nullptr;
    ~KeyHolder() {
        if (key != nullptr) ssh_key_free(key);
    }
};

/// Takes a libssh string that holds secret material: wipes it before freeing.
void freeSecretString(char* p) {
    if (p == nullptr) return;
    st::security::secureZero(p, std::strlen(p));
    ssh_string_free_char(p);
}

std::string cleanComment(const std::string& comment) {
    std::string out;
    for (const char c : comment) {
        const auto u = static_cast<unsigned char>(c);
        if (u >= 0x20 && u != 0x7f) out += c;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    while (!out.empty() && out.front() == ' ') out.erase(out.begin());
    return out;
}

}  // namespace

const char* displayName(KeyAlgorithm algorithm) noexcept {
    switch (algorithm) {
        case KeyAlgorithm::Ed25519: return "Ed25519";
        case KeyAlgorithm::Rsa3072: return "RSA 3072";
        case KeyAlgorithm::Rsa4096: return "RSA 4096";
    }
    return "?";
}

const char* defaultKeyFileName(KeyAlgorithm algorithm) noexcept {
    return algorithm == KeyAlgorithm::Ed25519 ? "id_ed25519" : "id_rsa";
}

std::variant<GeneratedKey, std::string> generateKey(const KeyGenRequest& request) {
    ensureLibraryInit();
    const bool ed = request.algorithm == KeyAlgorithm::Ed25519;
    const int bits = ed ? 0 : (request.algorithm == KeyAlgorithm::Rsa3072 ? 3072 : 4096);
    KeyHolder generated;
    if (ssh_pki_generate(ed ? SSH_KEYTYPE_ED25519 : SSH_KEYTYPE_RSA, bits, &generated.key) != SSH_OK || generated.key == nullptr) {
        return std::string("The key could not be generated.");
    }
    const char* pass = request.passphrase.empty() ? nullptr : request.passphrase.c_str();
    char* exported = nullptr;
    if (ssh_pki_export_privkey_base64_format(generated.key, pass, nullptr, nullptr, &exported, SSH_FILE_FORMAT_OPENSSH) != SSH_OK ||
        exported == nullptr) {
        freeSecretString(exported);
        return std::string("The private key could not be written in OpenSSH format.");
    }
    GeneratedKey out;
    out.privateKey = st::security::SecureString(exported);
    freeSecretString(exported);

    char* pub = nullptr;
    if (ssh_pki_export_pubkey_base64(generated.key, &pub) != SSH_OK || pub == nullptr) {
        return std::string("The public key could not be exported.");
    }
    const std::string base64 = pub;
    ssh_string_free_char(pub);
    const char* typeName = ssh_key_type_to_char(ssh_key_type(generated.key));
    if (typeName == nullptr) return std::string("The key type is unknown.");
    PublicKeyLine line{typeName, base64, cleanComment(request.comment)};
    if (!parsePublicKeyLine(line.text())) return std::string("The public key line is not valid.");
    out.publicKey = line.text();
    const auto fp = sha256Fingerprint(line.type, line.base64);
    if (!fp) return std::string("The key's fingerprint could not be computed.");
    out.fingerprint = *fp;

    // Check the export before anyone relies on it: it must load with the passphrase and be the same key.
    KeyHolder reread;
    if (ssh_pki_import_privkey_base64(out.privateKey.c_str(), pass, nullptr, nullptr, &reread.key) != SSH_OK || reread.key == nullptr ||
        ssh_key_cmp(generated.key, reread.key, SSH_KEY_CMP_PUBLIC) != 0) {
        return std::string("The exported private key could not be read back.");
    }
    const std::optional<bool> encrypted = privateKeyTextIsEncrypted(out.privateKey.view());
    if (!encrypted) return std::string("The exported private key is not in OpenSSH format.");
    out.encrypted = *encrypted;
    if (out.encrypted != (pass != nullptr)) {
        return std::string(pass != nullptr ? "The private key was not encrypted although a passphrase was given."
                                           : "The private key is encrypted although no passphrase was given.");
    }
    return out;
}

}  // namespace st::ssh
