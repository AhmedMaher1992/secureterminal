#pragma once

#include <atomic>

#include "conn/ConnConfig.h"
#include "conn/StreamTransport.h"
#include "conn/TelnetProtocol.h"

namespace st::conn {

/// StreamCodec adapter around the pure TelnetProtocol state machine.
class TelnetCodec final : public StreamCodec {
public:
    explicit TelnetCodec(const TelnetConfig& config);
    void opened(std::string& toPeer) override;
    void fromPeer(std::string_view data, std::string& toTerminal, std::string& toPeer) override;
    void fromTerminal(std::string_view data, std::string& toPeer) override;
    void fromTerminalBinary(std::string_view data, std::string& toPeer) override;
    void resized(int columns, int rows, std::string& toPeer) override;
    [[nodiscard]] bool wantsLocalEcho() const noexcept override { return m_localEcho.load(); }
    [[nodiscard]] const telnet::TelnetProtocol& protocol() const noexcept { return m_protocol; }

private:
    telnet::TelnetProtocol m_protocol;
    std::atomic<bool> m_localEcho{true};
};

/// Telnet over TCP (RFC 854/855). Unencrypted: the pane shows a permanent indicator.
class TelnetTransport final : public StreamTransport {
    Q_OBJECT
public:
    explicit TelnetTransport(TelnetConfig config, QObject* parent = nullptr);
    [[nodiscard]] QString displayTarget() const override;
    [[nodiscard]] const TelnetConfig& config() const noexcept { return m_config; }

protected:
    [[nodiscard]] std::unique_ptr<StreamDevice> createDevice() override;
    [[nodiscard]] std::unique_ptr<StreamCodec> createCodec() override;

private:
    TelnetConfig m_config;
};

}  // namespace st::conn
