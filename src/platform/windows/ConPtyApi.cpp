#include "platform/windows/ConPtyApi.h"

namespace st::platform::win {

const ConPtyApi* ConPtyApi::get() noexcept {
    static const ConPtyApi api = [] {
        ConPtyApi a;
        // kernel32 is always loaded; no LoadLibrary search path is involved.
        const HMODULE kernel = ::GetModuleHandleW(L"kernel32.dll");
        if (kernel != nullptr) {
            a.create = reinterpret_cast<CreateFn>(::GetProcAddress(kernel, "CreatePseudoConsole"));
            a.resize = reinterpret_cast<ResizeFn>(::GetProcAddress(kernel, "ResizePseudoConsole"));
            a.close = reinterpret_cast<CloseFn>(::GetProcAddress(kernel, "ClosePseudoConsole"));
        }
        return a;
    }();
    return (api.create != nullptr && api.resize != nullptr && api.close != nullptr) ? &api : nullptr;
}

}  // namespace st::platform::win
