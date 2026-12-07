#include "conn/TelnetTransport.h"

#include "conn/TcpDevice.h"

namespace st::conn {

TelnetCodec::TelnetCodec(const TelnetConfig& config) : m_protocol(telnet::Settings{config.terminalType, false}) {}

void TelnetCodec::opened(std::string& toPeer) { m_protocol.start(toPeer); }

void TelnetCodec::fromPeer(std::string_view data, std::string& toTerminal, std::string& toPeer) {
    m_protocol.receive(data, toTerminal, toPeer);
    m_localEcho = m_protocol.localEcho();
}

void TelnetCodec::fromTerminal(std::string_view data, std::string& toPeer) { m_protocol.send(data, toPeer); }

void TelnetCodec::fromTerminalBinary(std::string_view data, std::string& toPeer) { m_protocol.sendBinary(data, toPeer); }

void TelnetCodec::resized(int columns, int rows, std::string& toPeer) {
    m_protocol.setWindowSize(columns, rows, toPeer);  // NAWS, once the server enabled it
    m_localEcho = m_protocol.localEcho();
}

TelnetTransport::TelnetTransport(TelnetConfig config, QObject* parent) : StreamTransport(parent), m_config(std::move(config)) {}

QString TelnetTransport::displayTarget() const { return QString::fromStdString(displayEndpoint(m_config.endpoint)); }

std::unique_ptr<StreamDevice> TelnetTransport::createDevice() { return std::make_unique<TcpDevice>(m_config.endpoint); }

std::unique_ptr<StreamCodec> TelnetTransport::createCodec() { return std::make_unique<TelnetCodec>(m_config); }

}  // namespace st::conn
