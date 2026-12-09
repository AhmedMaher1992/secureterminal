#pragma once

#include <QByteArray>

#include "security/SecureString.h"

namespace st::ui {

/// The bytes a macro or logon credential step sends: the secret plus Enter when chosen, built in one allocation of the
/// final size (no reallocation leaves a copy behind). Phase 11.
[[nodiscard]] inline QByteArray secretBytes(const st::security::SecureString& secret, bool appendEnter) {
    QByteArray bytes;
    bytes.reserve(static_cast<qsizetype>(secret.size()) + 1);
    bytes.append(secret.view().data(), static_cast<qsizetype>(secret.size()));
    if (appendEnter) bytes.append('\r');
    return bytes;
}

/// Wipes the buffer of `bytes` in place, also when it is shared (QByteArray::fill would detach and wipe a fresh copy,
/// leaving the shared buffer with the secret), then releases it. Whoever received the bytes must have copied what it
/// needs during the call: every transport does (they copy into their own send buffers synchronously).
inline void wipeSent(QByteArray& bytes) noexcept {
    if (!bytes.isEmpty()) st::security::secureZero(const_cast<char*>(bytes.constData()), static_cast<std::size_t>(bytes.size()));
    bytes.clear();
}

}  // namespace st::ui
