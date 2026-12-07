#include "platform/windows/VirtualFileDrag.h"

#include <windows.h>
#include <ole2.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <iterator>
#include <deque>
#include <map>
#include <thread>

namespace st::platform::win {

// ------------------------------------------------------------------------------------------ VirtualFileData

void VirtualFileData::setReady(std::wstring path) {
    {
        std::lock_guard lock(m_mutex);
        if (m_status != Status::Waiting) return;
        m_status = Status::Ready;
        m_value = std::move(path);
    }
    m_changed.notify_all();
}

void VirtualFileData::setFailed(std::wstring reason) {
    {
        std::lock_guard lock(m_mutex);
        if (m_status != Status::Waiting) return;
        m_status = Status::Failed;
        m_value = std::move(reason);
    }
    m_changed.notify_all();
}

VirtualFileData::Status VirtualFileData::wait(std::chrono::milliseconds timeout, std::wstring& pathOrReason) {
    std::unique_lock lock(m_mutex);
    m_changed.wait_for(lock, timeout, [this] { return m_status != Status::Waiting; });
    pathOrReason = m_value;
    return m_status;
}

VirtualFileData::Status VirtualFileData::status() const {
    std::lock_guard lock(m_mutex);
    return m_status;
}

namespace {

std::mutex g_apartmentMutex;
std::string g_lastStreamApartment;

std::string currentApartment() {
    APTTYPE type{};
    APTTYPEQUALIFIER qualifier{};
    if (FAILED(CoGetApartmentType(&type, &qualifier))) return "none";
    switch (type) {
        case APTTYPE_MTA: return "MTA";
        case APTTYPE_STA: return "STA";
        case APTTYPE_MAINSTA: return "MainSTA";
        case APTTYPE_NA: return "NA";
        default: return "other";
    }
}

// ------------------------------------------------------------------------------------------ MTA host thread

/// One thread that keeps the multithreaded apartment alive and creates the streams in it. Intentionally leaked: it
/// must outlive every stream Explorer may still hold, up to process exit.
class MtaHost {
public:
    static MtaHost& instance() {
        static MtaHost* host = new MtaHost();
        return *host;
    }
    /// Runs `task` on the MTA thread and waits for it (only short tasks: create and marshal one stream).
    void run(const std::function<void()>& task) {
        std::mutex doneMutex;
        std::condition_variable doneCv;
        bool done = false;
        {
            std::lock_guard lock(m_mutex);
            m_tasks.push_back([&] {
                task();
                std::lock_guard l(doneMutex);
                done = true;
                doneCv.notify_one();
            });
        }
        m_cv.notify_one();
        std::unique_lock l(doneMutex);
        doneCv.wait(l, [&] { return done; });
    }

private:
    MtaHost() {
        std::thread([this] {
            (void)CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            for (;;) {
                std::function<void()> task;
                {
                    std::unique_lock lock(m_mutex);
                    m_cv.wait(lock, [this] { return !m_tasks.empty(); });
                    task = std::move(m_tasks.front());
                    m_tasks.pop_front();
                }
                task();
            }
        }).detach();
    }
    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::deque<std::function<void()>> m_tasks;
};

// ------------------------------------------------------------------------------------------ the stream

/// IStream over a local copy that may not exist yet. Free of apartment affinity (created in the MTA; every call may
/// arrive on any RPC thread), so all state is behind a mutex.
class VirtualFileStream final : public IStream {
public:
    VirtualFileStream(std::wstring name, std::uint64_t size, std::shared_ptr<VirtualFileData> data)
        : m_name(std::move(name)), m_size(size), m_data(std::move(data)) {
        std::lock_guard lock(g_apartmentMutex);
        g_lastStreamApartment = currentApartment();
    }

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (ppv == nullptr) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IStream || riid == IID_ISequentialStream) {
            *ppv = static_cast<IStream*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG left = --m_refs;
        if (left == 0) delete this;
        return left;
    }

    // ISequentialStream
    HRESULT STDMETHODCALLTYPE Read(void* buffer, ULONG count, ULONG* read) override {
        if (read != nullptr) *read = 0;
        if (buffer == nullptr) return STG_E_INVALIDPOINTER;
        std::lock_guard lock(m_mutex);
        if (HRESULT hr = ensureOpen(); FAILED(hr)) return hr;
        if (m_position >= m_size || count == 0) return S_FALSE;
        LARGE_INTEGER at;
        at.QuadPart = static_cast<LONGLONG>(m_position);
        if (!SetFilePointerEx(m_file, at, nullptr, FILE_BEGIN)) return STG_E_SEEKERROR;
        DWORD got = 0;
        if (!ReadFile(m_file, buffer, count, &got, nullptr)) return STG_E_READFAULT;
        m_position += got;
        if (read != nullptr) *read = got;
        return got == count ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Write(const void*, ULONG, ULONG*) override { return STG_E_ACCESSDENIED; }

    // IStream
    HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER move, DWORD origin, ULARGE_INTEGER* newPosition) override {
        std::lock_guard lock(m_mutex);
        LONGLONG base = 0;
        switch (origin) {
            case STREAM_SEEK_SET: base = 0; break;
            case STREAM_SEEK_CUR: base = static_cast<LONGLONG>(m_position); break;
            case STREAM_SEEK_END: base = static_cast<LONGLONG>(m_size); break;
            default: return STG_E_INVALIDFUNCTION;
        }
        const LONGLONG target = base + move.QuadPart;
        if (target < 0) return STG_E_INVALIDFUNCTION;
        m_position = static_cast<std::uint64_t>(target);
        if (newPosition != nullptr) newPosition->QuadPart = m_position;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER) override { return STG_E_ACCESSDENIED; }
    HRESULT STDMETHODCALLTYPE CopyTo(IStream* target, ULARGE_INTEGER count, ULARGE_INTEGER* readOut, ULARGE_INTEGER* writtenOut) override {
        if (target == nullptr) return STG_E_INVALIDPOINTER;
        std::uint64_t left = count.QuadPart, totalRead = 0, totalWritten = 0;
        std::vector<char> buffer(256 * 1024);
        HRESULT result = S_OK;
        while (left > 0) {
            ULONG got = 0;
            const HRESULT hr = Read(buffer.data(), static_cast<ULONG>(std::min<std::uint64_t>(left, buffer.size())), &got);
            if (FAILED(hr)) {
                result = hr;
                break;
            }
            if (got == 0) break;
            totalRead += got;
            ULONG put = 0;
            const HRESULT w = target->Write(buffer.data(), got, &put);
            totalWritten += put;
            if (FAILED(w)) {
                result = w;
                break;
            }
            left -= got;
        }
        if (readOut != nullptr) readOut->QuadPart = totalRead;
        if (writtenOut != nullptr) writtenOut->QuadPart = totalWritten;
        return result;
    }
    HRESULT STDMETHODCALLTYPE Commit(DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Revert() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INVALIDFUNCTION; }
    HRESULT STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INVALIDFUNCTION; }
    HRESULT STDMETHODCALLTYPE Stat(STATSTG* stat, DWORD flags) override {
        if (stat == nullptr) return STG_E_INVALIDPOINTER;
        *stat = STATSTG{};
        stat->type = STGTY_STREAM;
        stat->cbSize.QuadPart = m_size;
        stat->grfMode = STGM_READ;
        if ((flags & STATFLAG_NONAME) == 0) {
            const std::size_t bytes = (m_name.size() + 1) * sizeof(wchar_t);
            stat->pwcsName = static_cast<LPOLESTR>(CoTaskMemAlloc(bytes));
            if (stat->pwcsName == nullptr) return STG_E_INSUFFICIENTMEMORY;
            std::memcpy(stat->pwcsName, m_name.c_str(), bytes);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Clone(IStream**) override { return E_NOTIMPL; }

private:
    ~VirtualFileStream() {
        if (m_file != INVALID_HANDLE_VALUE) CloseHandle(m_file);
    }
    // Caller holds m_mutex. Waits (on this RPC thread, never the GUI thread) until the local copy exists.
    HRESULT ensureOpen() {
        if (m_file != INVALID_HANDLE_VALUE) return S_OK;
        std::wstring value;
        const auto status = m_data->wait(kVirtualFileReadTimeout, value);
        if (status != VirtualFileData::Status::Ready) return STG_E_READFAULT;
        m_file = CreateFileW(value.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                             FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        return m_file == INVALID_HANDLE_VALUE ? STG_E_FILENOTFOUND : S_OK;
    }

    std::atomic<ULONG> m_refs{1};
    std::wstring m_name;
    std::uint64_t m_size;
    std::shared_ptr<VirtualFileData> m_data;
    std::mutex m_mutex;
    std::uint64_t m_position = 0;
    HANDLE m_file = INVALID_HANDLE_VALUE;
};

/// Creates a stream in the MTA and returns a proxy usable on the calling (STA) thread. When Explorer receives this
/// proxy through the data object, COM points it at the MTA object, so Explorer's reads bypass the GUI thread.
IStream* createMtaStream(const VirtualFile& file) {
    IStream* marshalled = nullptr;
    HRESULT hr = E_FAIL;
    MtaHost::instance().run([&] {
        auto* stream = new VirtualFileStream(file.name, file.size, file.data);
        hr = CoMarshalInterThreadInterfaceInStream(IID_IStream, stream, &marshalled);
        stream->Release();  // the marshalled reference keeps it alive
    });
    if (FAILED(hr) || marshalled == nullptr) return nullptr;
    IStream* proxy = nullptr;
    if (FAILED(CoGetInterfaceAndReleaseStream(marshalled, IID_IStream, reinterpret_cast<void**>(&proxy)))) return nullptr;
    return proxy;
}

HGLOBAL copyGlobal(HGLOBAL source) {
    const SIZE_T size = GlobalSize(source);
    HGLOBAL copy = GlobalAlloc(GMEM_MOVEABLE, size);
    if (copy == nullptr) return nullptr;
    void* from = GlobalLock(source);
    void* to = GlobalLock(copy);
    if (from != nullptr && to != nullptr) std::memcpy(to, from, size);
    if (to != nullptr) GlobalUnlock(copy);
    if (from != nullptr) GlobalUnlock(source);
    return copy;
}

// ------------------------------------------------------------------------------------------ the data object

class VirtualFileDataObject final : public IDataObject, public IDataObjectAsyncCapability {
public:
    VirtualFileDataObject(std::vector<VirtualFile> files, VirtualFileCallbacks callbacks)
        : m_files(std::move(files)), m_callbacks(std::move(callbacks)), m_requested(m_files.size(), false) {
        m_cfDescriptor = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_FILEDESCRIPTORW));
        m_cfContents = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_FILECONTENTS));
        m_cfPreferred = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT));
    }

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (ppv == nullptr) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDataObject) {
            *ppv = static_cast<IDataObject*>(this);
        } else if (riid == __uuidof(IDataObjectAsyncCapability)) {
            *ppv = static_cast<IDataObjectAsyncCapability*>(this);
        } else {
            *ppv = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG left = --m_refs;
        if (left == 0) delete this;
        return left;
    }

    // IDataObject
    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* format, STGMEDIUM* medium) override {
        if (format == nullptr || medium == nullptr) return E_INVALIDARG;
        *medium = STGMEDIUM{};
        if (format->cfFormat == m_cfDescriptor && (format->tymed & TYMED_HGLOBAL) != 0) {
            HGLOBAL g = descriptor();
            if (g == nullptr) return E_OUTOFMEMORY;
            medium->tymed = TYMED_HGLOBAL;
            medium->hGlobal = g;
            return S_OK;
        }
        if (format->cfFormat == m_cfContents && (format->tymed & TYMED_ISTREAM) != 0) {
            if (format->lindex < 0 || static_cast<std::size_t>(format->lindex) >= m_files.size()) return DV_E_LINDEX;
            const auto index = static_cast<std::size_t>(format->lindex);
            if (!m_requested[index]) {
                m_requested[index] = true;
                if (m_callbacks.requestFile) m_callbacks.requestFile(index);  // quick: starts the download
            }
            IStream* stream = createMtaStream(m_files[index]);
            if (stream == nullptr) return E_OUTOFMEMORY;
            medium->tymed = TYMED_ISTREAM;
            medium->pstm = stream;
            return S_OK;
        }
        if (format->cfFormat == m_cfPreferred && (format->tymed & TYMED_HGLOBAL) != 0) {
            HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
            if (g == nullptr) return E_OUTOFMEMORY;
            *static_cast<DWORD*>(GlobalLock(g)) = DROPEFFECT_COPY;
            GlobalUnlock(g);
            medium->tymed = TYMED_HGLOBAL;
            medium->hGlobal = g;
            return S_OK;
        }
        if (const auto it = m_stored.find(format->cfFormat); it != m_stored.end() && (format->tymed & TYMED_HGLOBAL) != 0) {
            medium->tymed = TYMED_HGLOBAL;
            medium->hGlobal = copyGlobal(it->second);
            return medium->hGlobal != nullptr ? S_OK : E_OUTOFMEMORY;
        }
        return DV_E_FORMATETC;
    }
    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* format) override {
        if (format == nullptr) return E_INVALIDARG;
        if (format->cfFormat == m_cfDescriptor || format->cfFormat == m_cfPreferred) {
            return (format->tymed & TYMED_HGLOBAL) != 0 ? S_OK : DV_E_TYMED;
        }
        if (format->cfFormat == m_cfContents) return (format->tymed & TYMED_ISTREAM) != 0 ? S_OK : DV_E_TYMED;
        if (m_stored.count(format->cfFormat) != 0) return S_OK;
        return DV_E_FORMATETC;
    }
    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC*, FORMATETC* out) override {
        if (out != nullptr) out->ptd = nullptr;
        return E_NOTIMPL;
    }
    // The shell stores its own state here during a drop (drop description, performed effect ...).
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC* format, STGMEDIUM* medium, BOOL release) override {
        if (format == nullptr || medium == nullptr) return E_INVALIDARG;
        if (medium->tymed != TYMED_HGLOBAL || medium->hGlobal == nullptr) return E_NOTIMPL;
        HGLOBAL copy = copyGlobal(medium->hGlobal);
        if (copy == nullptr) return E_OUTOFMEMORY;
        if (const auto it = m_stored.find(format->cfFormat); it != m_stored.end()) GlobalFree(it->second);
        m_stored[format->cfFormat] = copy;
        if (release) ReleaseStgMedium(medium);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD direction, IEnumFORMATETC** out) override {
        if (out == nullptr) return E_POINTER;
        if (direction != DATADIR_GET) return E_NOTIMPL;
        FORMATETC formats[] = {
            {m_cfDescriptor, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL},
            {m_cfContents, nullptr, DVASPECT_CONTENT, -1, TYMED_ISTREAM},
            {m_cfPreferred, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL},
        };
        return SHCreateStdEnumFmtEtc(static_cast<UINT>(std::size(formats)), formats, out);
    }
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override { return OLE_E_ADVISENOTSUPPORTED; }

    // IDataObjectAsyncCapability: the target copies after the drop returns.
    HRESULT STDMETHODCALLTYPE SetAsyncMode(BOOL async) override {
        m_async = async;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetAsyncMode(BOOL* async) override {
        if (async == nullptr) return E_POINTER;
        *async = m_async;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE StartOperation(IBindCtx*) override {
        m_inOperation = TRUE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE InOperation(BOOL* inOperation) override {
        if (inOperation == nullptr) return E_POINTER;
        *inOperation = m_inOperation;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE EndOperation(HRESULT result, IBindCtx*, DWORD) override {
        m_inOperation = FALSE;
        if (m_callbacks.operationEnded) m_callbacks.operationEnded(SUCCEEDED(result));
        return S_OK;
    }

private:
    ~VirtualFileDataObject() {
        for (auto& [format, global] : m_stored) GlobalFree(global);
    }

    HGLOBAL descriptor() const {
        const std::size_t bytes = sizeof(FILEGROUPDESCRIPTORW) + (m_files.empty() ? 0 : (m_files.size() - 1) * sizeof(FILEDESCRIPTORW));
        HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
        if (g == nullptr) return nullptr;
        auto* group = static_cast<FILEGROUPDESCRIPTORW*>(GlobalLock(g));
        group->cItems = static_cast<UINT>(m_files.size());
        for (std::size_t i = 0; i < m_files.size(); ++i) {
            FILEDESCRIPTORW& d = group->fgd[i];
            d.dwFlags = static_cast<DWORD>(FD_FILESIZE | FD_PROGRESSUI | FD_ATTRIBUTES) | static_cast<DWORD>(FD_UNICODE);
            d.dwFileAttributes = FILE_ATTRIBUTE_NORMAL;
            d.nFileSizeHigh = static_cast<DWORD>(m_files[i].size >> 32);
            d.nFileSizeLow = static_cast<DWORD>(m_files[i].size & 0xFFFFFFFFu);
            if (m_files[i].modifiedUnix > 0) {
                // 100 ns intervals since 1601-01-01.
                const std::uint64_t t = (static_cast<std::uint64_t>(m_files[i].modifiedUnix) + 11644473600ull) * 10000000ull;
                d.ftLastWriteTime.dwLowDateTime = static_cast<DWORD>(t & 0xFFFFFFFFu);
                d.ftLastWriteTime.dwHighDateTime = static_cast<DWORD>(t >> 32);
                d.dwFlags |= FD_WRITESTIME;
            }
            wcsncpy_s(d.cFileName, m_files[i].name.c_str(), _TRUNCATE);
        }
        GlobalUnlock(g);
        return g;
    }

    std::atomic<ULONG> m_refs{1};
    std::vector<VirtualFile> m_files;
    VirtualFileCallbacks m_callbacks;
    std::vector<bool> m_requested;
    std::map<CLIPFORMAT, HGLOBAL> m_stored;
    CLIPFORMAT m_cfDescriptor = 0, m_cfContents = 0, m_cfPreferred = 0;
    BOOL m_async = TRUE;
    BOOL m_inOperation = FALSE;
};

class DropSource final : public IDropSource {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (ppv == nullptr) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDropSource) {
            *ppv = static_cast<IDropSource*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++m_refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG left = --m_refs;
        if (left == 0) delete this;
        return left;
    }
    HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL escape, DWORD keys) override {
        if (escape) return DRAGDROP_S_CANCEL;
        if ((keys & (MK_LBUTTON | MK_RBUTTON)) == 0) return DRAGDROP_S_DROP;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD) override { return DRAGDROP_S_USEDEFAULTCURSORS; }

private:
    std::atomic<ULONG> m_refs{1};
};

}  // namespace

IDataObject* createVirtualFileDataObject(std::vector<VirtualFile> files, VirtualFileCallbacks callbacks) {
    return new VirtualFileDataObject(std::move(files), std::move(callbacks));
}

bool runVirtualFileDrag(IDataObject* data) {
    if (data == nullptr) return false;
    auto* source = new DropSource();
    DWORD effect = DROPEFFECT_NONE;
    const HRESULT hr = DoDragDrop(data, source, DROPEFFECT_COPY, &effect);
    source->Release();
    return hr == DRAGDROP_S_DROP && effect != DROPEFFECT_NONE;
}

std::string lastStreamApartmentForTesting() {
    std::lock_guard lock(g_apartmentMutex);
    return g_lastStreamApartment;
}

}  // namespace st::platform::win
