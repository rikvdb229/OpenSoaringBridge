#include "uart_bus/esp_transport.hpp"

#include <esp_log.h>

namespace uart_bus {

namespace {
constexpr char TAG[] = "esp_xport";
}

std::optional<std::uint8_t> EspUartTransport::read_byte(int timeout_ms) {
    std::uint8_t b = 0;
    const std::size_t n = bus_.read(&b, 1, timeout_ms);
    if (n == 0) return std::nullopt;
    return b;
}

void EspUartTransport::write(std::span<const std::uint8_t> data) {
    if (!bus_.write(data)) {
        ESP_LOGW(TAG, "UART%d write short (%zu B)",
                 static_cast<int>(bus_.port()), data.size());
    }
}

void EspUartTransport::flush_input() {
    bus_.flush_rx();
}

}  // namespace uart_bus
