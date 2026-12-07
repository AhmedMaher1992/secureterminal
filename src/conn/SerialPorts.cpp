#include "conn/SerialPorts.h"

#include <windows.h>
#include <devguid.h>
#include <setupapi.h>

#include <algorithm>
#include <map>

#include "conn/ConnConfig.h"

namespace st::conn {

namespace {

std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring registryString(HKEY key, const wchar_t* value) {
    wchar_t buffer[256];
    DWORD size = sizeof buffer;
    DWORD type = 0;
    if (RegQueryValueExW(key, value, nullptr, &type, reinterpret_cast<BYTE*>(buffer), &size) != ERROR_SUCCESS || type != REG_SZ) return {};
    return std::wstring(buffer, wcsnlen(buffer, size / sizeof(wchar_t)));
}

std::wstring deviceProperty(HDEVINFO set, SP_DEVINFO_DATA& device, DWORD property) {
    wchar_t buffer[512];
    DWORD type = 0;
    if (!SetupDiGetDeviceRegistryPropertyW(set, &device, property, &type, reinterpret_cast<BYTE*>(buffer), sizeof buffer, nullptr)) return {};
    return std::wstring(buffer);  // REG_SZ, or the first string of a REG_MULTI_SZ
}

int portNumber(const std::string& name) { return std::atoi(name.c_str() + 3); }

}  // namespace

std::vector<SerialPortInfo> enumerateSerialPorts() {
    std::map<int, SerialPortInfo> ports;
    HDEVINFO set = SetupDiGetClassDevsW(&GUID_DEVCLASS_PORTS, nullptr, nullptr, DIGCF_PRESENT);
    if (set != INVALID_HANDLE_VALUE) {
        SP_DEVINFO_DATA device{};
        device.cbSize = sizeof device;
        for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &device); ++i) {
            HKEY key = SetupDiOpenDevRegKey(set, &device, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
            if (key == INVALID_HANDLE_VALUE) continue;
            const std::string name = narrow(registryString(key, L"PortName"));
            RegCloseKey(key);
            if (!isValidComPortName(name)) continue;  // LPT ports share the class
            SerialPortInfo info;
            info.name = name;
            info.friendlyName = narrow(deviceProperty(set, device, SPDRP_FRIENDLYNAME));
            info.hardwareId = narrow(deviceProperty(set, device, SPDRP_HARDWAREID));
            ports[portNumber(name)] = info;
        }
        SetupDiDestroyDeviceInfoList(set);
    }
    HKEY comm = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DEVICEMAP\\SERIALCOMM", 0, KEY_READ, &comm) == ERROR_SUCCESS) {
        wchar_t valueName[256];
        wchar_t data[64];
        for (DWORD i = 0;; ++i) {
            DWORD nameLength = 256;
            DWORD dataSize = sizeof data;
            DWORD type = 0;
            if (RegEnumValueW(comm, i, valueName, &nameLength, nullptr, &type, reinterpret_cast<BYTE*>(data), &dataSize) != ERROR_SUCCESS) break;
            if (type != REG_SZ) continue;
            const std::string name = narrow(std::wstring(data, wcsnlen(data, dataSize / sizeof(wchar_t))));
            if (isValidComPortName(name) && ports.count(portNumber(name)) == 0) ports[portNumber(name)] = SerialPortInfo{name, {}, {}};
        }
        RegCloseKey(comm);
    }
    std::vector<SerialPortInfo> out;
    for (auto& [number, info] : ports) out.push_back(std::move(info));
    return out;
}

std::string describe(const SerialPortInfo& port) {
    if (port.friendlyName.empty()) return port.name;
    // Friendly names usually end in "(COM3)"; drop that duplicate.
    std::string friendly = port.friendlyName;
    const std::string suffix = " (" + port.name + ")";
    if (friendly.size() > suffix.size() && friendly.compare(friendly.size() - suffix.size(), suffix.size(), suffix) == 0) {
        friendly.resize(friendly.size() - suffix.size());
    }
    return port.name + " - " + friendly;
}

}  // namespace st::conn
