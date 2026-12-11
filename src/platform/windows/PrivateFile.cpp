#include "platform/windows/PrivateFile.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <aclapi.h>

#include <algorithm>
#include <vector>

namespace st::platform::win {

namespace {

/// The current user's SID, kept alive by `storage`.
PSID currentUserSid(std::vector<unsigned char>& storage) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return nullptr;
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    storage.assign(size, 0);
    const bool ok = size != 0 && GetTokenInformation(token, TokenUser, storage.data(), size, &size) != 0;
    CloseHandle(token);
    return ok ? reinterpret_cast<TOKEN_USER*>(storage.data())->User.Sid : nullptr;
}

/// A protected descriptor whose DACL has one entry: the current user, full control (inherited by children when
/// `inheritable`), owner = the current user. The storage vectors keep the SID and ACL alive.
std::optional<WinError> userOnlyDescriptor(SECURITY_DESCRIPTOR& sd, std::vector<unsigned char>& sidStorage,
                                           std::vector<unsigned char>& aclStorage, bool inheritable) {
    PSID sid = currentUserSid(sidStorage);
    if (sid == nullptr) return makeWinErrorFromLastError("reading the current user's identity");
    aclStorage.assign(sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) + GetLengthSid(sid), 0);
    auto* acl = reinterpret_cast<PACL>(aclStorage.data());
    const DWORD inherit = inheritable ? (OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE) : 0;
    if (!InitializeAcl(acl, static_cast<DWORD>(aclStorage.size()), ACL_REVISION) ||
        !AddAccessAllowedAceEx(acl, ACL_REVISION, inherit, FILE_ALL_ACCESS, sid) ||
        !InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION) ||
        !SetSecurityDescriptorOwner(&sd, sid, FALSE) ||
        !SetSecurityDescriptorDacl(&sd, TRUE, acl, FALSE) ||
        !SetSecurityDescriptorControl(&sd, SE_DACL_PROTECTED, SE_DACL_PROTECTED)) {
        return makeWinErrorFromLastError("building the access rights");
    }
    return std::nullopt;
}

}  // namespace

std::optional<WinError> createPrivateDirectory(const std::wstring& path) {
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, FALSE};
    SECURITY_DESCRIPTOR sd{};
    std::vector<unsigned char> sidStorage;
    std::vector<unsigned char> aclStorage;
    if (auto e = userOnlyDescriptor(sd, sidStorage, aclStorage, true)) return e;
    sa.lpSecurityDescriptor = &sd;
    if (!CreateDirectoryW(path.c_str(), &sa)) return makeWinErrorFromLastError("creating the folder");
    return std::nullopt;
}

std::optional<WinError> writeNewFile(const std::wstring& path, std::string_view bytes, NewFileAccess access) {
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, FALSE};
    SECURITY_DESCRIPTOR sd{};
    std::vector<unsigned char> sidStorage;
    std::vector<unsigned char> aclStorage;
    if (access == NewFileAccess::UserOnly) {
        if (auto e = userOnlyDescriptor(sd, sidStorage, aclStorage, false)) return e;
        sa.lpSecurityDescriptor = &sd;
    }
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, &sa, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return makeWinErrorFromLastError("creating the file");
    std::optional<WinError> error;
    std::size_t done = 0;
    while (!error && done < bytes.size()) {
        const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(bytes.size() - done, 1u << 20));
        DWORD written = 0;
        if (!WriteFile(file, bytes.data() + done, chunk, &written, nullptr) || written == 0) {
            error = makeWinErrorFromLastError("writing the file");
        }
        done += written;
    }
    if (!error && !FlushFileBuffers(file)) error = makeWinErrorFromLastError("flushing the file");
    CloseHandle(file);
    if (error) DeleteFileW(path.c_str());  // only ever the file this call created (CREATE_NEW)
    return error;
}

bool isUserOnlyFile(const std::wstring& path, std::string* why, bool allowInherited) {
    const auto fail = [why](const char* reason) {
        if (why != nullptr) *why = reason;
        return false;
    };
    std::vector<unsigned char> sidStorage;
    PSID user = currentUserSid(sidStorage);
    if (user == nullptr) return fail("cannot read the current user's identity");
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &dacl, nullptr, &sd) !=
        ERROR_SUCCESS) {
        return fail("cannot read the file's access rights");
    }
    struct Free {
        PSECURITY_DESCRIPTOR p;
        ~Free() { LocalFree(p); }
    } freeSd{sd};
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    if (!GetSecurityDescriptorControl(sd, &control, &revision)) return fail("cannot read the descriptor control bits");
    if (!allowInherited && (control & SE_DACL_PROTECTED) == 0) return fail("the file inherits access rights from its folder");
    if (dacl == nullptr) return fail("the file has no access list (everyone has access)");
    if (dacl->AceCount == 0) return fail("the access list is empty");
    for (DWORD i = 0; i < dacl->AceCount; ++i) {
        void* ace = nullptr;
        if (!GetAce(dacl, i, &ace)) return fail("cannot read an access entry");
        const auto* header = static_cast<ACE_HEADER*>(ace);
        if (header->AceType != ACCESS_ALLOWED_ACE_TYPE) continue;  // deny entries only take access away
        const auto* allowed = static_cast<ACCESS_ALLOWED_ACE*>(ace);
        if (!EqualSid(const_cast<DWORD*>(&allowed->SidStart), user)) return fail("another account has access");
    }
    return true;
}

bool isReparsePoint(const std::wstring& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

namespace {
/// The default owner of objects this process creates: the user, or for an elevated administrator BUILTIN\Administrators.
PSID tokenDefaultOwner(std::vector<unsigned char>& storage) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return nullptr;
    DWORD size = 0;
    GetTokenInformation(token, TokenOwner, nullptr, 0, &size);
    storage.assign(size, 0);
    const bool ok = size != 0 && GetTokenInformation(token, TokenOwner, storage.data(), size, &size) != 0;
    CloseHandle(token);
    return ok ? reinterpret_cast<TOKEN_OWNER*>(storage.data())->Owner : nullptr;
}
}  // namespace

bool isOwnedByCurrentUser(const std::wstring& path) {
    std::vector<unsigned char> sidStorage, ownerStorage;
    PSID user = currentUserSid(sidStorage);
    if (user == nullptr) return false;
    // Phase 13 (found by the first CI run, whose account is an elevated administrator): objects such a process creates
    // without an explicit owner belong to its token's default owner (BUILTIN\Administrators), which counts as ours.
    PSID defaultOwner = tokenDefaultOwner(ownerStorage);
    // The object itself, never what a link points to.
    HANDLE h = CreateFileW(path.c_str(), READ_CONTROL, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    PSID owner = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    const DWORD rc = GetSecurityInfo(h, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION, &owner, nullptr, nullptr, nullptr, &sd);
    CloseHandle(h);
    const bool mine = rc == ERROR_SUCCESS && owner != nullptr && (EqualSid(owner, user) || (defaultOwner != nullptr && EqualSid(owner, defaultOwner)));
    LocalFree(sd);
    return mine;
}

namespace {
bool removeTreeAt(const std::wstring& dir, int depth) {
    if (depth > 64) return false;
    WIN32_FIND_DATAW data{};
    HANDLE find = FindFirstFileExW((dir + L"\\*").c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr, 0);
    bool ok = true;
    if (find != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring name = data.cFileName;
            if (name == L"." || name == L"..") continue;
            const std::wstring child = dir + L"\\" + name;
            const DWORD a = data.dwFileAttributes;
            if ((a & FILE_ATTRIBUTE_READONLY) != 0) SetFileAttributesW(child.c_str(), a & ~FILE_ATTRIBUTE_READONLY);
            if ((a & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                // A junction or symbolic link: remove the link itself, never what it points to.
                ok = ((a & FILE_ATTRIBUTE_DIRECTORY) != 0 ? RemoveDirectoryW(child.c_str()) : DeleteFileW(child.c_str())) && ok;
            } else if ((a & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                ok = removeTreeAt(child, depth + 1) && ok;
            } else {
                ok = DeleteFileW(child.c_str()) && ok;
            }
        } while (FindNextFileW(find, &data));
        FindClose(find);
    }
    return RemoveDirectoryW(dir.c_str()) && ok;
}
}  // namespace

bool removeTreeNoFollow(const std::wstring& path) {
    if (path.empty() || isReparsePoint(path)) return false;
    return removeTreeAt(path, 0);
}

}  // namespace st::platform::win
