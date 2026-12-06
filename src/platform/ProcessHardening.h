#pragma once

namespace st::platform {

/// Process-level security hardening; call first thing in main().
/// Windows: restricts DLL search to the application and System32 directories
/// (prevents DLL planting via the current directory/PATH) and terminates on
/// heap corruption. No-op elsewhere.
void hardenProcess() noexcept;

}  // namespace st::platform
