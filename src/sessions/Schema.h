#pragma once

#include <vector>

#include "storage/Migrations.h"

namespace st::sessions {

/// The schema history of the session database. Append new steps at the end; never edit or reorder an
/// existing step once a release has shipped (see docs/storage/migrations.md).
[[nodiscard]] const std::vector<storage::Migration>& sessionMigrations();

}  // namespace st::sessions
