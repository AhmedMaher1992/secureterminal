#pragma once

#include <string>
#include <vector>

namespace st::conn {

struct SerialPortInfo {
    std::string name;          // "COM3"
    std::string friendlyName;  // "USB Serial Device (COM3)"; empty when the driver gives none
    std::string hardwareId;    // "USB\VID_0403&PID_6001&REV_0600"; empty when unknown
};

/// Present COM ports with friendly names, sorted by number (Phase 10). Devices of the "Ports" setup class are listed
/// through SetupAPI; ports registered only in HKLM\HARDWARE\DEVICEMAP\SERIALCOMM (some virtual and multi-port drivers)
/// are added from there. Only names that are valid COM port names are returned. Takes a few milliseconds; call it when
/// a dialog opens, not in a loop.
[[nodiscard]] std::vector<SerialPortInfo> enumerateSerialPorts();

/// "COM3 - USB Serial Device" for combo boxes (just the name when there is no friendly name).
[[nodiscard]] std::string describe(const SerialPortInfo& port);

}  // namespace st::conn
