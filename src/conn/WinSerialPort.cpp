#include "conn/WinSerialPort.h"

#include <windows.h>

#include <algorithm>
#include <climits>

namespace st::conn {

struct WinSerialPort::Overlapped {
    OVERLAPPED ov{};
};

namespace {
HANDLE h(void* p) { return static_cast<HANDLE>(p); }

std::string win32Text(DWORD code) {
    char* buffer = nullptr;
    const DWORD n = FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                                   code, 0, reinterpret_cast<char*>(&buffer), 0, nullptr);
    std::string text = n > 0 && buffer != nullptr ? std::string(buffer, n) : std::string();
    if (buffer != nullptr) LocalFree(buffer);
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) text.pop_back();
    return "Win32 error " + std::to_string(code) + (text.empty() ? std::string() : ": " + text);
}
}  // namespace

ConnError WinSerialPort::mapError(unsigned long code, const std::string& port, bool opening) {
    switch (code) {
        case ERROR_FILE_NOT_FOUND:
        case ERROR_PATH_NOT_FOUND:
            // Retryable: a USB adapter may be plugged in (again) later.
            return ConnError{ConnErrorKind::NetworkUnreachable, port + " does not exist (is the adapter plugged in?)", win32Text(code)};
        case ERROR_ACCESS_DENIED:
        case ERROR_SHARING_VIOLATION:
            if (opening) {
                return ConnError{ConnErrorKind::ChannelOpenFailed, port + " is in use by another program (close it there, then reconnect)",
                                 win32Text(code)};
            }
            [[fallthrough]];
        case ERROR_DEVICE_REMOVED:
        case ERROR_BAD_COMMAND:
        case ERROR_GEN_FAILURE:
        case ERROR_DEV_NOT_EXIST:
        case ERROR_NOT_READY:
        case ERROR_OPERATION_ABORTED:
        case ERROR_INVALID_HANDLE:
            return ConnError{ConnErrorKind::ConnectionLost, "The serial device " + port + " was removed or stopped responding", win32Text(code)};
        case ERROR_INVALID_PARAMETER:
            return ConnError{ConnErrorKind::InvalidConfiguration, port + " does not support these settings (baud rate, data bits, parity or stop bits)",
                             win32Text(code)};
        default: break;
    }
    return ConnError{opening ? ConnErrorKind::ChannelOpenFailed : ConnErrorKind::ConnectionLost,
                     (opening ? "Cannot open " : "Serial I/O on ") + port + (opening ? "" : " failed"), win32Text(code)};
}

WinSerialPort::WinSerialPort()
    : m_handle(INVALID_HANDLE_VALUE),
      m_readEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
      m_writeEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr)),
      m_wakeEvent(CreateEventW(nullptr, FALSE, FALSE, nullptr)),
      m_readOv(new Overlapped),
      m_writeOv(new Overlapped) {}

WinSerialPort::~WinSerialPort() {
    close();
    CloseHandle(h(m_readEvent));
    CloseHandle(h(m_writeEvent));
    CloseHandle(h(m_wakeEvent));
    delete m_readOv;
    delete m_writeOv;
}

std::optional<ConnError> WinSerialPort::open(const SerialConfig& config) {
    if (auto problem = validate(config)) return ConnError{ConnErrorKind::InvalidConfiguration, *problem, {}};
    m_name = config.port;
    std::wstring path = L"\\\\.\\";
    for (char c : config.port) path += static_cast<wchar_t>(std::toupper(static_cast<unsigned char>(c)));
    HANDLE handle = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return mapError(GetLastError(), m_name, true);
    m_handle = handle;

    DCB dcb{};
    dcb.DCBlength = sizeof dcb;
    if (!GetCommState(handle, &dcb)) {
        const DWORD code = GetLastError();
        close();
        return mapError(code, m_name, true);
    }
    dcb.BaudRate = config.baudRate;
    dcb.ByteSize = static_cast<BYTE>(config.dataBits);
    dcb.fBinary = TRUE;
    dcb.fParity = config.parity != Parity::None;
    switch (config.parity) {
        case Parity::None: dcb.Parity = NOPARITY; break;
        case Parity::Odd: dcb.Parity = ODDPARITY; break;
        case Parity::Even: dcb.Parity = EVENPARITY; break;
        case Parity::Mark: dcb.Parity = MARKPARITY; break;
        case Parity::Space: dcb.Parity = SPACEPARITY; break;
    }
    switch (config.stopBits) {
        case StopBits::One: dcb.StopBits = ONESTOPBIT; break;
        case StopBits::OnePointFive: dcb.StopBits = ONE5STOPBITS; break;
        case StopBits::Two: dcb.StopBits = TWOSTOPBITS; break;
    }
    dcb.fOutxCtsFlow = config.flowControl == FlowControl::RtsCts;
    dcb.fRtsControl = config.flowControl == FlowControl::RtsCts ? RTS_CONTROL_HANDSHAKE : (config.rts ? RTS_CONTROL_ENABLE : RTS_CONTROL_DISABLE);
    dcb.fOutxDsrFlow = FALSE;
    dcb.fDtrControl = config.dtr ? DTR_CONTROL_ENABLE : DTR_CONTROL_DISABLE;
    dcb.fDsrSensitivity = FALSE;
    dcb.fOutX = config.flowControl == FlowControl::XonXoff;
    dcb.fInX = config.flowControl == FlowControl::XonXoff;
    dcb.XonChar = 0x11;
    dcb.XoffChar = 0x13;
    dcb.XonLim = 2048;
    dcb.XoffLim = 512;
    dcb.fErrorChar = FALSE;
    dcb.fNull = FALSE;
    dcb.fAbortOnError = FALSE;  // a framing or parity error must not stall every later operation
    if (!SetCommState(handle, &dcb)) {
        const DWORD code = GetLastError();
        close();
        return mapError(code == ERROR_GEN_FAILURE ? ERROR_INVALID_PARAMETER : code, m_name, true);
    }
    COMMTIMEOUTS timeouts{};
    timeouts.ReadIntervalTimeout = MAXDWORD;
    timeouts.ReadTotalTimeoutMultiplier = MAXDWORD;
    timeouts.ReadTotalTimeoutConstant = 200;  // a read with nothing to read completes empty after 200 ms
    timeouts.WriteTotalTimeoutConstant = 0;
    timeouts.WriteTotalTimeoutMultiplier = 0;
    SetCommTimeouts(handle, &timeouts);
    SetupComm(handle, 64 * 1024, 64 * 1024);
    PurgeComm(handle, PURGE_RXCLEAR | PURGE_TXCLEAR);
    return std::nullopt;
}

void WinSerialPort::close() noexcept {
    if (m_handle == INVALID_HANDLE_VALUE) return;
    cancelAll();
    CloseHandle(h(m_handle));
    m_handle = INVALID_HANDLE_VALUE;
}

SerialPort::Op WinSerialPort::startRead(char* buffer, std::size_t capacity) {
    Op op;
    m_readOv->ov = OVERLAPPED{};
    m_readOv->ov.hEvent = h(m_readEvent);
    ResetEvent(h(m_readEvent));
    DWORD got = 0;
    if (ReadFile(h(m_handle), buffer, static_cast<DWORD>(std::min<std::size_t>(capacity, INT_MAX)), &got, &m_readOv->ov)) {
        op.bytes = got;
        return op;
    }
    const DWORD code = GetLastError();
    if (code == ERROR_IO_PENDING) {
        m_readPending = true;
        op.status = Op::Status::Pending;
        return op;
    }
    op.status = Op::Status::Failed;
    op.error = mapError(code, m_name, false);
    return op;
}

SerialPort::Op WinSerialPort::finishRead() {
    Op op;
    DWORD got = 0;
    m_readPending = false;
    if (!GetOverlappedResult(h(m_handle), &m_readOv->ov, &got, FALSE)) {
        op.status = Op::Status::Failed;
        op.error = mapError(GetLastError(), m_name, false);
        return op;
    }
    op.bytes = got;
    return op;
}

SerialPort::Op WinSerialPort::startWrite(const char* data, std::size_t size) {
    Op op;
    m_writeOv->ov = OVERLAPPED{};
    m_writeOv->ov.hEvent = h(m_writeEvent);
    ResetEvent(h(m_writeEvent));
    DWORD put = 0;
    if (WriteFile(h(m_handle), data, static_cast<DWORD>(std::min<std::size_t>(size, INT_MAX)), &put, &m_writeOv->ov)) {
        op.bytes = put;
        return op;
    }
    const DWORD code = GetLastError();
    if (code == ERROR_IO_PENDING) {
        m_writePending = true;
        op.status = Op::Status::Pending;
        return op;
    }
    op.status = Op::Status::Failed;
    op.error = mapError(code, m_name, false);
    return op;
}

SerialPort::Op WinSerialPort::finishWrite() {
    Op op;
    DWORD put = 0;
    m_writePending = false;
    if (!GetOverlappedResult(h(m_handle), &m_writeOv->ov, &put, FALSE)) {
        op.status = Op::Status::Failed;
        op.error = mapError(GetLastError(), m_name, false);
        return op;
    }
    op.bytes = put;
    return op;
}

SerialPort::Ready WinSerialPort::wait(bool readPending, bool writePending, std::chrono::milliseconds timeout) {
    HANDLE handles[3];
    DWORD count = 0;
    int readIndex = -1, writeIndex = -1;
    handles[count++] = h(m_wakeEvent);
    if (readPending) {
        readIndex = static_cast<int>(count);
        handles[count++] = h(m_readEvent);
    }
    if (writePending) {
        writeIndex = static_cast<int>(count);
        handles[count++] = h(m_writeEvent);
    }
    Ready ready;
    const DWORD rc = WaitForMultipleObjects(count, handles, FALSE, static_cast<DWORD>(std::max<long long>(0, timeout.count())));
    if (rc == WAIT_TIMEOUT || rc == WAIT_FAILED) return ready;
    // Several may be signalled at once: check each without waiting.
    ready.woken = WaitForSingleObject(h(m_wakeEvent), 0) == WAIT_OBJECT_0 || rc == WAIT_OBJECT_0;
    if (readIndex >= 0) ready.read = WaitForSingleObject(h(m_readEvent), 0) == WAIT_OBJECT_0;
    if (writeIndex >= 0) ready.write = WaitForSingleObject(h(m_writeEvent), 0) == WAIT_OBJECT_0;
    return ready;
}

void WinSerialPort::cancelAll() noexcept {
    if (m_handle == INVALID_HANDLE_VALUE) return;
    if (m_readPending || m_writePending) {
        CancelIoEx(h(m_handle), nullptr);
        DWORD n = 0;
        // Bounded: a cancelled operation completes promptly; the wait below never exceeds one second per operation.
        if (m_readPending) {
            WaitForSingleObject(h(m_readEvent), 1000);
            GetOverlappedResult(h(m_handle), &m_readOv->ov, &n, FALSE);
            m_readPending = false;
        }
        if (m_writePending) {
            WaitForSingleObject(h(m_writeEvent), 1000);
            GetOverlappedResult(h(m_handle), &m_writeOv->ov, &n, FALSE);
            m_writePending = false;
        }
    }
}

void WinSerialPort::wake() noexcept { SetEvent(h(m_wakeEvent)); }

std::optional<ConnError> WinSerialPort::setLines(bool dtr, bool rts) {
    if (!EscapeCommFunction(h(m_handle), dtr ? SETDTR : CLRDTR)) return mapError(GetLastError(), m_name, false);
    if (!EscapeCommFunction(h(m_handle), rts ? SETRTS : CLRRTS)) {
        const DWORD code = GetLastError();
        if (code != ERROR_INVALID_PARAMETER) return mapError(code, m_name, false);  // RTS under handshake control
    }
    return std::nullopt;
}

std::optional<ConnError> WinSerialPort::sendBreak(std::chrono::milliseconds duration) {
    if (!SetCommBreak(h(m_handle))) return mapError(GetLastError(), m_name, false);
    Sleep(static_cast<DWORD>(std::clamp<long long>(duration.count(), 1, 2000)));  // worker thread; bounded to 2 s
    if (!ClearCommBreak(h(m_handle))) return mapError(GetLastError(), m_name, false);
    return std::nullopt;
}

std::optional<SerialPort::ModemLines> WinSerialPort::modemLines() {
    DWORD status = 0;
    if (!GetCommModemStatus(h(m_handle), &status)) return std::nullopt;
    ModemLines lines;
    lines.cts = (status & MS_CTS_ON) != 0;
    lines.dsr = (status & MS_DSR_ON) != 0;
    lines.ring = (status & MS_RING_ON) != 0;
    lines.dcd = (status & MS_RLSD_ON) != 0;
    return lines;
}

std::optional<ConnError> WinSerialPort::checkPresent() {
    DWORD errors = 0;
    COMSTAT stat{};
    if (!ClearCommError(h(m_handle), &errors, &stat)) return mapError(GetLastError(), m_name, false);
    return std::nullopt;
}

}  // namespace st::conn
