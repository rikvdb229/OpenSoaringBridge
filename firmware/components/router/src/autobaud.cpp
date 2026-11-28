#include "router/autobaud.hpp"

#include <cstdint>
#include <span>

#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "nmea/line_reader.hpp"

namespace router {

namespace {

constexpr char TAG[] = "autobaud";

bool probe_one(uart_bus::UartBus& bus, int baud,
               int per_baud_listen_ms, int lock_window_ms) {
    if (bus.baud() != baud) {
        if (!bus.set_baud(baud)) return false;
        // MAX3232 + UART resync settling before we trust framing on the new rate.
        vTaskDelay(pdMS_TO_TICKS(50));
        bus.flush_rx();
    }
    nmea::LineReader reader;
    std::uint8_t buf[64];
    const int64_t start_us    = esp_timer_get_time();
    const int64_t deadline_us = start_us + static_cast<int64_t>(per_baud_listen_ms) * 1000;
    const int64_t window_us   = static_cast<int64_t>(lock_window_ms) * 1000;
    int64_t first_line_us = -1;
    while (esp_timer_get_time() < deadline_us) {
        const std::size_t n = bus.read(buf, sizeof(buf), 100);
        if (n == 0) continue;
        reader.push(std::span<const std::uint8_t>(buf, n));
        while (auto line = reader.pop_line()) {
            const int64_t now_us = esp_timer_get_time();
            if (first_line_us < 0) {
                first_line_us = now_us;
            } else if ((now_us - first_line_us) <= window_us) {
                return true;
            } else {
                // Window between line 1 and line 2 expired. Slide forward —
                // this line becomes the new candidate "first".
                first_line_us = now_us;
            }
        }
    }
    return false;
}

}  // namespace

AutobaudResult detect(uart_bus::UartBus& bus,
                      int stored_baud,
                      int per_baud_listen_ms,
                      int lock_window_ms) {
    AutobaudResult result{};
    result.baud = stored_baud;

    ESP_LOGI(TAG, "sweep starting: stored=%d, %dms/baud, lock=%dms",
             stored_baud, per_baud_listen_ms, lock_window_ms);

    if (probe_one(bus, stored_baud, per_baud_listen_ms, lock_window_ms)) {
        result.detected = true;
        result.baud     = stored_baud;
        ESP_LOGI(TAG, "locked at stored %d Bd", stored_baud);
        return result;
    }

    for (const int cand : kCandidateBauds) {
        if (cand == stored_baud) continue;
        ESP_LOGI(TAG, "trying %d Bd...", cand);
        if (probe_one(bus, cand, per_baud_listen_ms, lock_window_ms)) {
            result.detected            = true;
            result.baud                = cand;
            result.changed_from_stored = true;
            ESP_LOGI(TAG, "locked at %d Bd (auto-detected, stored was %d)",
                     cand, stored_baud);
            return result;
        }
    }

    if (bus.baud() != stored_baud) {
        bus.set_baud(stored_baud);
        bus.flush_rx();
    }
    ESP_LOGW(TAG, "no lock — keeping stored %d Bd", stored_baud);
    return result;
}

}  // namespace router
