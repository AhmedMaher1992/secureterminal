#pragma once

#include <QByteArray>
#include <string>
#include <vector>

#include "sessions/OtherImports.h"

namespace st::sessions {

/// SecureCRT's XML settings export (docs/sessions/session-manager.md, "SecureCRT"). At most this many bytes; a real export
/// needs about 17 KB for each session.
inline constexpr qsizetype kMaxSecureCrtBytes = 64 * 1024 * 1024;

/// Reads the sessions and their folders from an export. Only the values named in secureCrtValueNames() are read; every
/// other element, a password among them, is skipped by the parser without its text being looked at. Document types and
/// entities are refused. Thread-safe.
[[nodiscard]] ParseResult bundleFromSecureCrt(const QByteArray& xml, const ImportDefaults& defaults);
[[nodiscard]] const std::vector<std::string>& secureCrtValueNames();

}  // namespace st::sessions
