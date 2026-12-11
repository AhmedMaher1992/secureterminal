#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "platform/windows/WinError.h"

namespace st::platform::win {

enum class NewFileAccess {
    UserOnly,   // protected DACL with a single entry: the current user, full control; owner = the current user
    Inherited,  // the folder's inherited permissions (a public key, a text file)
};

/// Creates `path`, which must not exist (CREATE_NEW: an existing file is never replaced or opened), writes all of
/// `bytes` and flushes them. With UserOnly the access rights are set atomically at creation, so there is no moment in
/// which another account could open the file. If anything fails after the file was created, the half-written file is
/// deleted again. nullopt on success.
[[nodiscard]] std::optional<WinError> writeNewFile(const std::wstring& path, std::string_view bytes, NewFileAccess access);

/// Creates the folder `path` (it must not exist) with the same user-only protected DACL as a UserOnly file; files
/// created inside inherit it. nullopt on success.
[[nodiscard]] std::optional<WinError> createPrivateDirectory(const std::wstring& path);

/// True when the file's DACL is protected (nothing inherited) and every entry allows access to the current user only.
/// `why` receives a short reason when it is not. For tests and the key generator's own check.
[[nodiscard]] bool isUserOnlyFile(const std::wstring& path, std::string* why = nullptr, bool allowInherited = false);

/// Phase 13: true for a junction, symbolic link or any other reparse point (the link itself is examined).
[[nodiscard]] bool isReparsePoint(const std::wstring& path);
/// Phase 13: true when `path` itself (a link is not followed) is owned by the current user or by the process token's
/// default owner (BUILTIN\Administrators for an elevated administrator).
[[nodiscard]] bool isOwnedByCurrentUser(const std::wstring& path);
/// Phase 13: deletes the folder `path` and everything below it without ever following a junction or symbolic link:
/// a link found inside is removed as a link, its target is never entered. `path` itself must not be a link (false).
/// True when everything was removed.
[[nodiscard]] bool removeTreeNoFollow(const std::wstring& path);

}  // namespace st::platform::win
