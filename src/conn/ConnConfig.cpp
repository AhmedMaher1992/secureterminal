#include "conn/ConnConfig.h"

#include <algorithm>
#include <cctype>

#include "ssh/SshConfig.h"

namespace st::conn {

std::string displayEndpoint(const TcpEndpoint& endpoint) {
    const bool v6 = endpoint.host.find(':') != std::string::npos;
    return (v6 ? "[" + endpoint.host + "]" : endpoint.host) + ":" + std::to_string(endpoint.port);
}

std::string displaySerial(const SerialConfig& c) {
    static const char parity[] = {'N', 'O', 'E', 'M', 'S'};
    const char* stop = c.stopBits == StopBits::One ? "1" : (c.stopBits == StopBits::Two ? "2" : "1.5");
    return c.port + " " + std::to_string(c.baudRate) + " " + std::to_string(c.dataBits) + parity[static_cast<int>(c.parity)] + stop;
}

bool isValidComPortName(const std::string& name) {
    if (name.size() < 4 || name.size() > 6) return false;
    for (int i = 0; i < 3; ++i) {
        if (std::toupper(static_cast<unsigned char>(name[static_cast<std::size_t>(i)])) != "COM"[i]) return false;
    }
    if (name[3] < '1' || name[3] > '9') return false;
    if (!std::all_of(name.begin() + 3, name.end(), [](char c) { return c >= '0' && c <= '9'; })) return false;
    return std::stoi(name.substr(3)) <= 256;
}

std::optional<std::string> validate(const TcpEndpoint& endpoint) {
    if (endpoint.host.empty() || !st::ssh::isValidHostName(endpoint.host)) return std::string("Invalid host name or address");
    if (endpoint.port == 0) return std::string("Port must be between 1 and 65535");
    if (endpoint.connectTimeout.count() < 1000 || endpoint.connectTimeout.count() > 600000) {
        return std::string("Connection timeout must be between 1 and 600 seconds");
    }
    return std::nullopt;
}

std::optional<std::string> validate(const SerialConfig& c) {
    if (!isValidComPortName(c.port)) return std::string("The serial port must be a COM port such as COM3");
    if (c.baudRate < 50 || c.baudRate > 4000000) return std::string("Baud rate must be between 50 and 4,000,000");
    if (c.dataBits < 5 || c.dataBits > 8) return std::string("Data bits must be 5, 6, 7 or 8");
    if (c.stopBits == StopBits::OnePointFive && c.dataBits != 5) return std::string("1.5 stop bits are only possible with 5 data bits");
    if (c.stopBits == StopBits::Two && c.dataBits == 5) return std::string("2 stop bits are not possible with 5 data bits");
    return std::nullopt;
}

}  // namespace st::conn
