#include "platform/ProcessHardening.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace st::platform {

void hardenProcess() noexcept {
#ifdef _WIN32
    SetDllDirectoryW(L"");
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    HeapSetInformation(nullptr, HeapEnableTerminationOnCorruption, nullptr, 0);
#endif
}

}  // namespace st::platform
