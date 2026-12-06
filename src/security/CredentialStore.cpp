#include "security/CredentialStore.h"

namespace st::security {

const char* toString(CredentialStatus status) noexcept {
    switch (status) {
        case CredentialStatus::Ok: return "ok";
        case CredentialStatus::NotFound: return "not found";
        case CredentialStatus::AccessDenied: return "access denied";
        case CredentialStatus::Unavailable: return "unavailable";
        case CredentialStatus::InvalidArgument: return "invalid argument";
    }
    return "?";
}

}  // namespace st::security
