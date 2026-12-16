#include "platform/windows/BlockingIo.h"

#include <windows.h>

#include <chrono>

namespace st::platform::win {

void IoThreadEnd::finished() {
    std::lock_guard lock(m_mutex);
    m_finished = true;
    m_changed.notify_all();
}

void IoThreadEnd::joinCancellingIo(std::thread& thread) {
    if (!thread.joinable()) return;
    {
        std::unique_lock lock(m_mutex);
        while (!m_finished) {
            // Nothing happens when the thread is not in a call at this moment; the next round finds it in one.
            (void)::CancelSynchronousIo(static_cast<HANDLE>(thread.native_handle()));
            m_changed.wait_for(lock, std::chrono::milliseconds(5));
        }
    }
    thread.join();
}

}  // namespace st::platform::win
