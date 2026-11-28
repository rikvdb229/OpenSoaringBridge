#include "uart_bus/bus.hpp"

#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace uart_bus {

namespace {
constexpr char TAG[] = "uart_bus";
}

UartBus::UartBus(const Config& cfg) : cfg_(cfg), budget_(cfg.baud) {
    tx_lock_ = xSemaphoreCreateMutex();
    configASSERT(tx_lock_);
    const uart_config_t params = {
        .baud_rate           = cfg_.baud,
        .data_bits           = UART_DATA_8_BITS,
        .parity              = UART_PARITY_DISABLE,
        .stop_bits           = UART_STOP_BITS_1,
        .flow_ctrl           = UART_HW_FLOWCTRL_DISABLE,
        .rx_flow_ctrl_thresh = 0,
        .source_clk          = UART_SCLK_DEFAULT,
        .flags               = {},
    };

    ESP_ERROR_CHECK(uart_driver_install(cfg_.port,
                                        cfg_.rx_buf_size,
                                        cfg_.tx_buf_size,
                                        cfg_.event_queue_depth,
                                        nullptr,
                                        0));
    installed_ = true;
    ESP_ERROR_CHECK(uart_param_config(cfg_.port, &params));
    ESP_ERROR_CHECK(uart_set_pin(cfg_.port, cfg_.tx_pin, cfg_.rx_pin,
                                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));

    // MAX3232 charge-pump settle time before the first transmission on RS-232 side.
    vTaskDelay(pdMS_TO_TICKS(100));

    ESP_LOGI(TAG, "UART%d up: %d-8N1 tx=%d rx=%d",
             static_cast<int>(cfg_.port), cfg_.baud,
             static_cast<int>(cfg_.tx_pin), static_cast<int>(cfg_.rx_pin));
}

UartBus::~UartBus() {
    if (installed_) {
        uart_driver_delete(cfg_.port);
    }
}

std::size_t UartBus::read(std::uint8_t* buf, std::size_t len, int timeout_ms) {
    const int n = uart_read_bytes(cfg_.port, buf, len, pdMS_TO_TICKS(timeout_ms));
    return (n < 0) ? 0 : static_cast<std::size_t>(n);
}

bool UartBus::write(std::span<const std::uint8_t> data) {
    // uart_write_bytes blocks until the TX buffer accepts everything; ESP-IDF
    // does not expose a per-call deadline on this path, so the previously-
    // declared `timeout_ms` parameter was always ignored. Removed to keep
    // the API honest — see the header comment.
    const int n = uart_write_bytes(cfg_.port, data.data(), data.size());
    return n == static_cast<int>(data.size());
}

bool UartBus::write_line(std::span<const std::uint8_t> line, bool essential) {
    // The driver stores each write with some bookkeeping, so ask for more room
    // than the line itself. With this room free, uart_write_bytes cannot wait.
    constexpr std::size_t kDriverOverhead = 64;

    xSemaphoreTake(tx_lock_, portMAX_DELAY);
    const std::int64_t now_us = esp_timer_get_time();
    bool ok = budget_.admit(line.size(), essential, now_us);
    if (ok) {
        std::size_t room = 0;
        if (uart_get_tx_buffer_free_size(cfg_.port, &room) != ESP_OK
                || room < line.size() + kDriverOverhead) {
            ok = false;
        }
    }
    if (ok) {
        ok = uart_write_bytes(cfg_.port, line.data(), line.size())
             == static_cast<int>(line.size());
    }
    if (!ok) {
        tx_dropped_ = tx_dropped_ + 1;
        tx_last_drop_us_ = now_us;
    }
    xSemaphoreGive(tx_lock_);
    return ok;
}

void UartBus::flush_rx() {
    uart_flush_input(cfg_.port);
}

bool UartBus::set_baud(int baud) {
    const esp_err_t err = uart_set_baudrate(cfg_.port, baud);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "UART%d set_baud(%d) failed: %s",
                 static_cast<int>(cfg_.port), baud, esp_err_to_name(err));
        return false;
    }
    cfg_.baud = baud;
    xSemaphoreTake(tx_lock_, portMAX_DELAY);
    budget_.set_baud(baud);
    xSemaphoreGive(tx_lock_);
    ESP_LOGI(TAG, "UART%d baud -> %d", static_cast<int>(cfg_.port), baud);
    return true;
}

}  // namespace uart_bus
