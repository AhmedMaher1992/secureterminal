#pragma once

#include "conn/ConnConfig.h"
#include "conn/LineMapping.h"
#include "conn/StreamTransport.h"

namespace st::conn {

/// Bytes in, bytes out (Phase 10). The only processing is the optional newline mapping and local echo; nothing the peer
/// sends is interpreted beyond what the terminal engine does with any output.
class RawCodec final : public StreamCodec {
public:
    explicit RawCodec(LineOptions options) : m_map(options) {}
    void fromPeer(std::string_view data, std::string& toTerminal, std::string& toPeer) override;
    void fromTerminal(std::string_view data, std::string& toPeer) override;
    void fromPeerBinary(std::string_view data, std::string& toTerminal, std::string& toPeer) override {
        (void)toPeer;
        toTerminal.append(data);
    }
    [[nodiscard]] bool wantsLocalEcho() const noexcept override { return m_map.options().localEcho; }

private:
    LineMapping m_map;
};

class RawTcpTransport final : public StreamTransport {
    Q_OBJECT
public:
    explicit RawTcpTransport(RawTcpConfig config, QObject* parent = nullptr);
    [[nodiscard]] QString displayTarget() const override;
    [[nodiscard]] const RawTcpConfig& config() const noexcept { return m_config; }

protected:
    [[nodiscard]] std::unique_ptr<StreamDevice> createDevice() override;
    [[nodiscard]] std::unique_ptr<StreamCodec> createCodec() override;

private:
    RawTcpConfig m_config;
};

}  // namespace st::conn
