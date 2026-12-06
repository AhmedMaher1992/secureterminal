#pragma once

#include <string>
#include <string_view>

namespace st::log {

/// Returns a copy of `text` with likely secrets masked: `password=...`
/// style key/value pairs and PEM private-key blocks. Applied to every log
/// message before it is queued, so secrets never reach a sink.
[[nodiscard]] std::string redact(std::string_view text);

}  // namespace st::log
