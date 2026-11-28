#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include <driver/gpio.h>
#include <driver/uart.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include "port_config/tx_budget.hpp"

namespace uart_bus {

// RAII wrapper around ESP-IDF uart_driver_install + uart_param_config + uart_set_pin.
// One instance per UART port. Not copyable/movable — the underlying driver is a
// unique hardware resource.
class UartBus {
public:
    struct Config {
        uart_port_t port;
        int         baud;
        gpio_num_t  tx_pin;
        gpio_num_t  rx_pin;
        int         rx_buf_size = 2048;
        int         tx_buf_size = 512;
        int         event_queue_depth = 20;
    };

    explicit UartBus(const Config& cfg);
    ~UartBus();

    UartBus(const UartBus&)            = delete;
    UartBus& operator=(const UartBus&) = delete;

    // Block up to timeout_ms waiting for data. Returns actual byte count (may be 0 on timeout).
    std::size_t read(std::uint8_t* buf, std::size_t len, int timeout_ms);

    // Write the full buffer. Returns true on success; false if a short write
    // occurred. Note: ESP-IDF's uart_write_bytes blocks until the entire span
    // is queued into the TX buffer; there is no per-call deadline parameter
    // exposed by the IDF, so an explicit timeout would be misleading. Add
    // one back if/when uart_write_bytes_with_break or a non-blocking variant
    // is wired in.
    bool write(std::span<const std::uint8_t> data);

    // Send one complete line to an instrument, or drop it: this call never
    // waits for the wire. Use it for everything sent to an instrument port.
    // The line is dropped (returns false) when the port already has about
    // 1.5 s of data waiting; `essential` lines (position, waypoint) may use
    // room that other lines must leave free. See port_config::TxBudget.
    // Safe to call from several tasks.
    bool write_line(std::span<const std::uint8_t> line, bool essential);

    // Lines write_line() has dropped since boot.
    std::uint32_t tx_dropped() const { return tx_dropped_; }
    // esp_timer time of the last drop, 0 when nothing was dropped yet.
    std::int64_t tx_last_drop_us() const { return tx_last_drop_us_; }

    // Discard all pending RX bytes (e.g. before a mode change).
    void flush_rx();

    // Change the baud rate at runtime via uart_set_baudrate(). Caller is
    // responsible for not racing the UART read loop — used at boot from
    // the autobaud sweep before the router has started consuming bytes.
    bool set_baud(int baud);

    uart_port_t port() const { return cfg_.port; }
    int         baud() const { return cfg_.baud; }

private:
    Config cfg_;
    bool   installed_ = false;

    SemaphoreHandle_t       tx_lock_ = nullptr;   // guards budget_ and the write
    port_config::TxBudget   budget_;
    volatile std::uint32_t  tx_dropped_ = 0;
    volatile std::int64_t   tx_last_drop_us_ = 0;
};

}  // namespace uart_bus
