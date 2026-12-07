#include "conn/RawTcpTransport.h"

#include "conn/TcpDevice.h"

namespace st::conn {

void RawCodec::fromPeer(std::string_view data, std::string& toTerminal, std::string& toPeer) {
    (void)toPeer;
    toTerminal += m_map.incoming(data);
}

void RawCodec::fromTerminal(std::string_view data, std::string& toPeer) { toPeer += m_map.outgoing(data); }

RawTcpTransport::RawTcpTransport(RawTcpConfig config, QObject* parent) : StreamTransport(parent), m_config(std::move(config)) {}

QString RawTcpTransport::displayTarget() const { return QString::fromStdString(displayEndpoint(m_config.endpoint)); }

std::unique_ptr<StreamDevice> RawTcpTransport::createDevice() { return std::make_unique<TcpDevice>(m_config.endpoint); }

std::unique_ptr<StreamCodec> RawTcpTransport::createCodec() { return std::make_unique<RawCodec>(m_config.line); }

}  // namespace st::conn
