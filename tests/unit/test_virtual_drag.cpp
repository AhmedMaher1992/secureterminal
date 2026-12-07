// Phase 10: the virtual-file drag source used for SFTP drags to Explorer. A "drop target" thread in its own STA plays
// Explorer: it receives the data object marshalled from the GUI thread, asks for the file descriptor and contents and
// reads the stream. The decisive check: once the stream has been handed out, reads complete while the GUI thread is
// blocked and pumps no messages, so a slow download can never block the GUI thread (or the drop).
#include <QtTest>

#include <windows.h>
#include <ole2.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <atomic>
#include <future>
#include <thread>

#include "drop_target.h"
#include "platform/windows/VirtualFileDrag.h"

using namespace st::platform::win;
using namespace std::chrono_literals;
using namespace droptest;

namespace {

QString writeTemp(const QTemporaryDir& dir, const QString& name, const QByteArray& bytes) {
    const QString path = dir.filePath(name);
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly)) return {};
    f.write(bytes);
    return path;
}

}  // namespace

class TestVirtualDrag : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() { QVERIFY(SUCCEEDED(OleInitialize(nullptr))); }

    void descriptorListsNamesSizesAndAsks() {
        std::vector<VirtualFile> files(2);
        files[0].name = L"report.pdf";
        files[0].size = 5'000'000'000ull;  // more than 4 GiB: both size halves are used
        files[0].modifiedUnix = 1'700'000'000;
        files[1].name = L"über.txt";
        files[1].size = 3;
        IDataObject* data = createVirtualFileDataObject(files, {});
        FORMATETC fmt{cf(CFSTR_FILEDESCRIPTORW), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        QCOMPARE(data->QueryGetData(&fmt), S_OK);
        STGMEDIUM medium{};
        QCOMPARE(data->GetData(&fmt, &medium), S_OK);
        const auto* group = static_cast<const FILEGROUPDESCRIPTORW*>(GlobalLock(medium.hGlobal));
        QCOMPARE(group->cItems, 2u);
        QCOMPARE(QString::fromWCharArray(group->fgd[0].cFileName), QStringLiteral("report.pdf"));
        QCOMPARE((static_cast<quint64>(group->fgd[0].nFileSizeHigh) << 32) | group->fgd[0].nFileSizeLow, 5'000'000'000ull);
        QVERIFY(group->fgd[0].dwFlags & FD_PROGRESSUI);
        QVERIFY(group->fgd[0].dwFlags & FD_WRITESTIME);
        QVERIFY(!(group->fgd[1].dwFlags & FD_WRITESTIME));
        QCOMPARE(QString::fromWCharArray(group->fgd[1].cFileName), QString::fromUtf8("über.txt"));
        GlobalUnlock(medium.hGlobal);
        ReleaseStgMedium(&medium);

        // Asynchronous by default: Explorer completes the drop and copies afterwards.
        IDataObjectAsyncCapability* async = nullptr;
        QCOMPARE(data->QueryInterface(__uuidof(IDataObjectAsyncCapability), reinterpret_cast<void**>(&async)), S_OK);
        BOOL mode = FALSE;
        QCOMPARE(async->GetAsyncMode(&mode), S_OK);
        QVERIFY(mode);
        async->Release();

        FORMATETC contents{cf(CFSTR_FILECONTENTS), nullptr, DVASPECT_CONTENT, 7, TYMED_ISTREAM};
        QCOMPARE(data->GetData(&contents, &medium), DV_E_LINDEX);
        // The shell stores its own formats on the object during a drop.
        HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, 4);
        *static_cast<DWORD*>(GlobalLock(g)) = 0x1234;
        GlobalUnlock(g);
        STGMEDIUM set{};
        set.tymed = TYMED_HGLOBAL;
        set.hGlobal = g;
        FORMATETC custom{cf(L"Logical Performed DropEffect"), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        QCOMPARE(data->SetData(&custom, &set, TRUE), S_OK);
        QCOMPARE(data->GetData(&custom, &medium), S_OK);
        QCOMPARE(*static_cast<DWORD*>(GlobalLock(medium.hGlobal)), DWORD{0x1234});
        GlobalUnlock(medium.hGlobal);
        ReleaseStgMedium(&medium);
        data->Release();
    }

    void readsWaitForTheDataOffTheGuiThread() {
        QTemporaryDir dir;
        QByteArray payload(3 * 1024 * 1024 + 17, '\0');
        for (int i = 0; i < payload.size(); ++i) payload[i] = static_cast<char>((i * 131) ^ (i >> 9));
        std::vector<VirtualFile> files(1);
        files[0].name = L"big.bin";
        files[0].size = static_cast<std::uint64_t>(payload.size());
        auto state = files[0].data;
        std::atomic<int> requests{0};
        std::thread::id requestThread;
        VirtualFileCallbacks callbacks;
        callbacks.requestFile = [&](std::size_t index) {
            QCOMPARE(index, std::size_t{0});
            requestThread = std::this_thread::get_id();
            ++requests;
        };
        IDataObject* data = createVirtualFileDataObject(files, callbacks);
        // Declared before the target thread so it runs first on an early return: a failed check must not leave the
        // target's read waiting for data while its thread is joined.
        const auto unblock = qScopeGuard([state] { state->setFailed(L"test ended"); });
        TargetThread target(data);
        QVERIFY(target.ok());
        std::promise<void> gotStream;
        auto gotStreamFuture = gotStream.get_future();
        auto result = target.run([&](IDataObject* remote) -> QByteArray {
            FORMATETC fmt{cf(CFSTR_FILECONTENTS), nullptr, DVASPECT_CONTENT, 0, TYMED_ISTREAM};
            STGMEDIUM medium{};
            if (FAILED(remote->GetData(&fmt, &medium))) return "GETDATA FAILED";
            gotStream.set_value();
            STATSTG stat{};
            medium.pstm->Stat(&stat, STATFLAG_NONAME);
            if (stat.cbSize.QuadPart != static_cast<ULONGLONG>(payload.size())) return "WRONG SIZE";
            QByteArray bytes = readAll(medium.pstm);  // waits for the data, served in the MTA
            ReleaseStgMedium(&medium);
            return bytes;
        });
        // The GetData call needs the GUI thread (the data object lives in its apartment): pump until it returned.
        QVERIFY(pumpUntil(gotStreamFuture, 10000));
        QCOMPARE(requests.load(), 1);
        QVERIFY(requestThread == std::this_thread::get_id());  // the download is started on the GUI thread
        QCOMPARE(QString::fromStdString(lastStreamApartmentForTesting()), QStringLiteral("MTA"));

        // From here on the GUI thread pumps nothing. The reader is already waiting; it must finish anyway.
        std::this_thread::sleep_for(300ms);
        QCOMPARE(result.wait_for(0ms), std::future_status::timeout);  // still waiting for the download
        const QString path = writeTemp(dir, "big.bin", payload);
        state->setReady(path.toStdWString());
        QCOMPARE(result.wait_for(20s), std::future_status::ready);  // no message pumping on this thread
        const QByteArray got = result.get();
        QCOMPARE(got.size(), payload.size());
        QVERIFY(got == payload);
        data->Release();
    }

    void aFailedDownloadIsAReadFault() {
        std::vector<VirtualFile> files(1);
        files[0].name = L"gone.bin";
        files[0].size = 10;
        auto state = files[0].data;
        IDataObject* data = createVirtualFileDataObject(files, {});
        const auto unblock = qScopeGuard([state] { state->setFailed(L"test ended"); });
        TargetThread target(data);
        std::promise<void> gotStream;
        auto gotStreamFuture = gotStream.get_future();
        auto result = target.run([&](IDataObject* remote) -> QByteArray {
            FORMATETC fmt{cf(CFSTR_FILECONTENTS), nullptr, DVASPECT_CONTENT, 0, TYMED_ISTREAM};
            STGMEDIUM medium{};
            if (FAILED(remote->GetData(&fmt, &medium))) return "GETDATA FAILED";
            gotStream.set_value();
            char b[16];
            ULONG got = 0;
            const HRESULT hr = medium.pstm->Read(b, sizeof b, &got);
            ReleaseStgMedium(&medium);
            return hr == STG_E_READFAULT ? "read fault" : "unexpected";
        });
        QVERIFY(pumpUntil(gotStreamFuture, 10000));
        state->setFailed(L"connection lost");
        QCOMPARE(result.wait_for(20s), std::future_status::ready);
        QCOMPARE(result.get(), QByteArray("read fault"));
        data->Release();
    }

    void endOperationIsReported() {
        std::vector<VirtualFile> files(1);
        files[0].name = L"x";
        std::optional<bool> ended;
        VirtualFileCallbacks callbacks;
        callbacks.operationEnded = [&](bool ok) { ended = ok; };
        IDataObject* data = createVirtualFileDataObject(files, callbacks);
        IDataObjectAsyncCapability* async = nullptr;
        QCOMPARE(data->QueryInterface(__uuidof(IDataObjectAsyncCapability), reinterpret_cast<void**>(&async)), S_OK);
        QCOMPARE(async->StartOperation(nullptr), S_OK);
        BOOL in = FALSE;
        async->InOperation(&in);
        QVERIFY(in);
        QCOMPARE(async->EndOperation(S_OK, nullptr, DROPEFFECT_COPY), S_OK);
        QCOMPARE(ended, std::optional<bool>(true));
        async->Release();
        data->Release();
    }

    void cleanupTestCase() { OleUninitialize(); }
};

QTEST_GUILESS_MAIN(TestVirtualDrag)
#include "test_virtual_drag.moc"
