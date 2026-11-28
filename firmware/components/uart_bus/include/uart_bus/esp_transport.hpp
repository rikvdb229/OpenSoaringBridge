#pragma once

#include <cstdint>
#include <optional>
#include <span>

#include "flarm_session/transport.hpp"
#include "uart_bus/bus.hpp"

namespace uart_bus {

// Adapter: exposes a UartBus as a flarm_session::Transport so the same
// protocol/session code that runs in the host_tests/live `flarm_live` binary
// also runs on the ESP32. This is the only IDF-specific transport impl.
class EspUartTransport : public flarm_session::Transport {
public:
    explicit EspUartTransport(UartBus& bus) : bus_(bus) {}

    std::optional<std::uint8_t> read_byte(int timeout_ms) override;
    void write(std::span<const std::uint8_t> data) override;
    void flush_input() override;

private:
    UartBus& bus_;
};

}  // namespace uart_bus
