#pragma once
// A stand-in for Explorer as a drop target (Phase 10): a thread in its own single-threaded apartment that receives a
// data object marshalled from the GUI thread and reads virtual files from it.
#include <QByteArray>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>

#include <windows.h>
#include <ole2.h>
#include <shlobj.h>

#include <atomic>
#include <functional>
#include <future>
#include <memory>
#include <thread>

namespace droptest {

using namespace std::chrono_literals;

inline CLIPFORMAT cf(const wchar_t* name) { return static_cast<CLIPFORMAT>(RegisterClipboardFormatW(name)); }

inline QByteArray readAll(IStream* stream) {
    QByteArray out;
    char buffer[65536];
    for (;;) {
        ULONG got = 0;
        const HRESULT hr = stream->Read(buffer, sizeof buffer, &got);
        if (FAILED(hr)) return QByteArray("READ FAILED ") + QByteArray::number(static_cast<qint64>(hr), 16);
        out.append(buffer, static_cast<qsizetype>(got));
        if (got == 0 || hr == S_FALSE) return out;
    }
}

/// Plays a drop target in its own single-threaded apartment.
class TargetThread {
public:
    explicit TargetThread(IDataObject* data) {
        IStream* marshalled = nullptr;
        m_ok = SUCCEEDED(CoMarshalInterThreadInterfaceInStream(IID_IDataObject, data, &marshalled));
        m_marshalled = marshalled;
    }
    /// Runs `body` on the target thread with the unmarshalled data object.
    std::future<QByteArray> run(std::function<QByteArray(IDataObject*)> body) {
        auto promise = std::make_shared<std::promise<QByteArray>>();
        auto future = promise->get_future();
        IStream* marshalled = m_marshalled;
        m_thread = std::thread([this, marshalled, promise, body = std::move(body)] {
            (void)CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            IDataObject* remote = nullptr;
            if (FAILED(CoGetInterfaceAndReleaseStream(marshalled, IID_IDataObject, reinterpret_cast<void**>(&remote)))) {
                promise->set_value("UNMARSHAL FAILED");
            } else {
                promise->set_value(body(remote));
                remote->Release();
            }
            CoUninitialize();
            m_done = true;
        });
        return future;
    }
    /// Ends the target thread. Its last calls (releasing the data object) go to the GUI thread's apartment, so the GUI
    /// thread keeps pumping messages while it waits.
    void finish() {
        if (!m_thread.joinable()) return;
        while (!m_done.load()) QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        m_thread.join();
    }
    ~TargetThread() { finish(); }
    [[nodiscard]] bool ok() const { return m_ok; }

private:
    bool m_ok = false;
    std::atomic<bool> m_done{false};
    IStream* m_marshalled = nullptr;
    std::thread m_thread;
};

/// Pumps the GUI thread's messages until `future` is ready (the target's GetData calls arrive as window messages).
template <typename T>
inline bool pumpUntil(std::future<T>& future, int ms) {
    QElapsedTimer t;
    t.start();
    while (future.wait_for(0ms) != std::future_status::ready) {
        if (t.elapsed() > ms) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
    return true;
}


}  // namespace droptest
