#pragma once

#include <QByteArray>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "sessions/Model.h"

namespace st::sessions {

class SessionManager;

/// Versioned JSON export/import of folders, sessions (with forwarding rules and jump chains) and terminal profiles
/// (Phase 9). An export never contains a secret or a credential reference: passwords and passphrases stay in the
/// Windows Credential Manager of the exporting machine. An import is untrusted input: it is parsed strictly, previewed,
/// never overwrites anything, and turns imported forwarding rules and agent forwarding off.
inline constexpr const char* kExportFormat = "securet-sessions";
/// 2 (Phase 10) adds Telnet, serial and raw TCP sessions; 3 (Phase 10) adds macros and buttons (a credential step is
/// a reference, never a secret) and a file-local key per session; 4 (1.1) adds the tab colour and the NAME of a session's
/// credential set (nothing else of the set). Older versions are still
/// read; 1.0 refuses version 4 with "written by a newer version".
inline constexpr int kExportVersion = 5;
inline constexpr int kOldestImportVersion = 1;
inline constexpr std::size_t kMaxImportBytes = 16 * 1024 * 1024;

/// Exports everything (or only `sessionIds` when not empty, with the folders and profiles they use, their buttons and
/// the macros those buttons run; global buttons and other macros only in a full export).
[[nodiscard]] QByteArray exportSessions(SessionManager& manager, const std::vector<Id>& sessionIds = {});

/// The parsed content of an export file, before it touches the database.
struct ImportBundle {
    struct FolderEntry {
        std::string key;                 // file-local identity
        std::string name;
        std::optional<std::string> parent;
    };
    struct SessionEntry {
        SavedSession session;            // ids, timestamps and credential references cleared
        std::optional<std::string> folderKey;
        std::optional<std::string> profileName;
        std::optional<std::string> credentialSetName;  // version 4: attached when a set of that name exists here
        std::optional<std::string> key;  // file-local identity (buttons refer to it); version 3
    };
    struct ButtonEntry {
        MacroButton button;              // ids, session and macro references cleared
        std::optional<std::string> sessionKey;  // nullopt: global
        std::optional<std::string> macroName;   // RunMacro: the macro, by name (in the file or already present)
        std::string folderName;                 // version 5; empty: the first folder here
    };
    std::vector<FolderEntry> folders;
    std::vector<TerminalProfile> profiles;
    std::vector<SessionEntry> sessions;
    std::vector<Macro> macros;           // ids and timestamps cleared
    std::vector<std::string> commandFolders;  // version 5: names, in order
    std::vector<ButtonEntry> buttons;
    std::vector<std::string> notes;      // what the import changed on the way in (rules disabled, ...)
};

/// The default session as text: the session part of an export for every protocol, so it can hold no secret.
[[nodiscard]] std::string sessionTemplateJson(const SavedSession& values);
[[nodiscard]] std::optional<SavedSession> parseSessionTemplate(const std::string& json, std::string* error = nullptr);

/// Parses and validates an export. Errors name the first problem; nothing is partially accepted.
struct ParseResult {
    std::optional<ImportBundle> bundle;
    std::string error;
};
[[nodiscard]] ParseResult parseExport(const QByteArray& json);

/// What applying a bundle would do. Every item that would collide with existing data is a conflict whose action the
/// user chooses; the default is to skip it. Nothing existing is ever replaced.
struct ImportPlan {
    enum class Kind { Folder, Profile, Session, Macro, Button };
    enum class Status { New, Existing, Conflict, Invalid };
    enum class Action { Import, Skip, ImportAsCopy };
    struct Item {
        Kind kind = Kind::Session;
        std::size_t index = 0;           // into the bundle's vector for that kind
        std::string displayName;         // "Folder/Sub/session"
        Status status = Status::New;
        Action action = Action::Import;
        std::string problem;             // Invalid: why; Conflict: what it collides with
        std::string detail;              // Macro, Button: what would be sent, for the preview
    };
    std::vector<Item> items;
    [[nodiscard]] int count(Status s) const;
};
[[nodiscard]] ImportPlan planImport(SessionManager& manager, const ImportBundle& bundle);

struct ImportReport {
    int folders = 0;
    int profiles = 0;
    int sessions = 0;
    int macros = 0;
    int buttons = 0;
    int skipped = 0;
    std::vector<std::string> errors;
    std::vector<std::string> notes;  // what is different from the file although it worked
};
/// Applies the plan (only items whose action is Import or ImportAsCopy).
[[nodiscard]] ImportReport applyImport(SessionManager& manager, const ImportBundle& bundle, const ImportPlan& plan);

}  // namespace st::sessions
