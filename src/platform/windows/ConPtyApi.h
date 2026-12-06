#pragma once

#include <windows.h>

namespace st::platform::win {

// The Pseudoconsole API, resolved from kernel32 at run time. Resolving it
// dynamically lets the application start on Windows versions without ConPTY
// (before 10.0.17763 / 1809) and report that cleanly instead of failing to load.
struct ConPtyApi {
    using CreateFn = HRESULT(WINAPI*)(COORD, HANDLE, HANDLE, DWORD, HPCON*);
    using ResizeFn = HRESULT(WINAPI*)(HPCON, COORD);
    using CloseFn = void(WINAPI*)(HPCON);

    CreateFn create = nullptr;
    ResizeFn resize = nullptr;
    CloseFn close = nullptr;

    // Returns nullptr when the pseudoconsole API is unavailable.
    [[nodiscard]] static const ConPtyApi* get() noexcept;
};

}  // namespace st::platform::win
