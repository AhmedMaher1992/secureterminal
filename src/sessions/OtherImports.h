#pragma once

#include <map>
#include <optional>
#include <string>
#include <vector>

#include "sessions/Model.h"
#include "sessions/Portability.h"
#include "textimport/DelimitedText.h"

namespace st::sessions {

// Imports from other programs' files and settings (docs/sessions/session-manager.md). They only build an ImportBundle:
// preview, validation and conflict choices are those of the session import (planImport / applyImport). No password is
// ever read, converted or stored.

/// Values for what the source does not say.
struct ImportDefaults {
    SavedSession base;           // the default session (new sessions start with it)
    std::string username;        // for SSH sessions without a user name; empty: they are shown as invalid
};

/// One table row per session. `columns[i]` says what column i is; several columns may have no use (Ignore). Rows without a
/// host and name are skipped. A row whose address carries a password is refused; the note names the row, not the text.
[[nodiscard]] ImportBundle bundleFromTable(const st::textimport::Table& table, const std::vector<st::textimport::Field>& columns, const ImportDefaults& defaults);
/// "ssh", "SSH2", "telnet", "raw", "tcp", "serial" ...; nullopt: not known.
[[nodiscard]] std::optional<Protocol> protocolFromWord(const std::string& word);

/// A PuTTY saved session as the registry holds it: value name -> text (numbers in decimal).
struct PuttySession {
    std::string name;
    std::map<std::string, std::string> values;
};
/// The only values that are ever asked for. The proxy password is not among them, and neither is anything that holds a
/// command.
[[nodiscard]] const std::vector<std::string>& puttyValueNames();
[[nodiscard]] ImportBundle bundleFromPutty(const std::vector<PuttySession>& sessions, const ImportDefaults& defaults);
/// PuTTY's registry key names: %XX escapes.
[[nodiscard]] std::string unescapePuttyName(const std::string& key);

}  // namespace st::sessions
