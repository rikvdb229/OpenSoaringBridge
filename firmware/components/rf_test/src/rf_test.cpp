#include "rf_test/rf_test.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <mutex>

#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "ble_nmea/server.hpp"
#include "rf_test/logic.hpp"
#include "wifi_ap/ap.hpp"

namespace rf_test {

namespace {

constexpr char TAG[] = "rf_test";

// One tick paces both the RSSI sampling and the dummy stream. The driver's
// RSSI is already an average, so sampling faster would add nothing.
constexpr TickType_t kTick = pdMS_TO_TICKS(1000);

Config     g_cfg;
std::mutex g_mu;  // WiFi event task, NimBLE host task, rf_test task, httpd
State      g_state;

std::uint32_t now_s() {
    return static_cast<std::uint32_t>(esp_timer_get_time() / 1000000);
}

bool real_nmea() {
    return g_cfg.real_nmea_active && g_cfg.real_nmea_active();
}

void on_wifi_client(const std::uint8_t* mac, bool joined, std::uint16_t reason) {
    Mac m;
    std::memcpy(m.data(), mac, m.size());
    const std::lock_guard<std::mutex> lk(g_mu);
    if (joined) {
        g_state.wifi.on_join(m, now_s());
    } else {
        g_state.wifi.on_leave(m, reason, now_s());
    }
}

void on_ble_link(bool connected, int reason) {
    const std::lock_guard<std::mutex> lk(g_mu);
    if (connected) {
        g_state.ble.connected = true;
    } else {
        note_disconnect(g_state.ble, static_cast<std::uint16_t>(reason));
    }
}

void send_dummy_batch() {
    std::uint32_t tick;
    {
        const std::lock_guard<std::mutex> lk(g_mu);
        tick = g_state.stream.ticks++;
        g_state.stream.lines += kDummySentencesPerTick;
    }
    for (const auto& line : dummy_sentences(tick)) g_cfg.stream_line(line);
}

void task(void*) {
    std::array<wifi_ap::ClientRssi, WifiTable::kMaxClients> raw;
    std::array<StaReading, WifiTable::kMaxClients> stations;
    TickType_t wake = xTaskGetTickCount();
    for (;;) {
        // The radio calls and real_nmea() take their own locks, so they run
        // outside g_mu.
        const unsigned n = wifi_ap::client_rssi(raw.data(), raw.size());
        for (unsigned i = 0; i < n; ++i) {
            std::copy(std::begin(raw[i].mac), std::end(raw[i].mac), stations[i].mac.begin());
            stations[i].rssi = raw[i].rssi;
        }
        std::int8_t ble_rssi = 0;
        const bool have_ble_rssi = ble_nmea::read_rssi(ble_rssi);
        const bool ble_subscribed = ble_nmea::subscribed();
        const auto ble_notifies = static_cast<std::uint32_t>(ble_nmea::notifies_sent());
        const bool real = real_nmea();

        bool send = false;
        std::string json;
        {
            const std::lock_guard<std::mutex> lk(g_mu);
            g_state.wifi.on_poll(std::span<const StaReading>(stations.data(), n), now_s());
            if (have_ble_rssi) {
                g_state.ble.connected = true;  // covers a connect before start()
                record_ble_rssi(g_state.ble, ble_rssi);
            }
            g_state.ble_subscribed = ble_subscribed;
            g_state.ble_notifies   = ble_notifies;
            const bool was_on = g_state.stream.enabled;
            send = g_state.stream.should_send(real);
            if (was_on && !send) ESP_LOGW(TAG, "real NMEA seen, dummy stream stopped");
            json = to_json(g_state, now_s());
        }

        if (send) send_dummy_batch();
        if (g_cfg.publish) g_cfg.publish(json);
        vTaskDelayUntil(&wake, kTick);
    }
}

}  // namespace

void start(const Config& cfg) {
    g_cfg = cfg;
    g_state.ble_enabled = cfg.ble_enabled;
    wifi_ap::set_client_event_callback(&on_wifi_client);
    ble_nmea::set_link_callback(&on_ble_link);
    xTaskCreate(&task, "rf_test", 4096, nullptr, 3, nullptr);
    ESP_LOGI(TAG, "RF monitor started");
}

std::string snapshot_json() {
    const std::lock_guard<std::mutex> lk(g_mu);
    return to_json(g_state, now_s());
}

void reset() {
    const std::lock_guard<std::mutex> lk(g_mu);
    reset(g_state, now_s());
}

bool set_stream(bool on) {
    const bool real = real_nmea();
    const std::lock_guard<std::mutex> lk(g_mu);
    const bool ok = g_state.stream.set(on, real);
    ESP_LOGW(TAG, "dummy NMEA stream %s", !ok ? "refused (real NMEA)" : on ? "ON" : "off");
    return ok;
}

}  // namespace rf_test
