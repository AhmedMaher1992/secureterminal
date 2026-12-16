#pragma once

#include <condition_variable>
#include <mutex>
#include <thread>

namespace st::platform::win {

/// A thread that reads or writes files, and an end that does not wait for a hanging network drive: joinCancellingIo() cancels the
/// call the thread is in, again and again until the thread has said finished(). The thread must end by itself when a call
/// fails.
class IoThreadEnd {
public:
    /// The last thing the thread does.
    void finished();
    void joinCancellingIo(std::thread& thread);

private:
    std::mutex m_mutex;
    std::condition_variable m_changed;
    bool m_finished = false;
};

}  // namespace st::platform::win
