#include "wifi_ap/ap.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>

#include <esp_event.h>
#include <esp_log.h>
#include <esp_mac.h>
#include <esp_netif.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <nvs_flash.h>

namespace wifi_ap {

std::string default_ssid() {
    std::string ssid = Config{}.ssid;
    std::uint8_t mac[6] = {};
    if (esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP) == ESP_OK) {
        char suffix[6];
        std::snprintf(suffix, sizeof(suffix), "-%02X%02X", mac[4], mac[5]);
        ssid += suffix;
    }
    return ssid;
}

namespace {

constexpr char TAG[] = "wifi_ap";

std::string       s_current_ssid;
std::atomic<bool> s_started{false};
std::atomic<ClientEventCallback> s_client_event_cb{nullptr};

// Monotonic ms since boot. Used to time the L2-join → IP-assigned gap so we
// can tell a Windows-DHCP flake (join with no IP-assigned event within seconds)
// from a healthy join. esp_timer_get_time() returns microseconds.
inline uint32_t now_ms() {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

void on_wifi_event(void* /*arg*/, esp_event_base_t base, int32_t id, void* data) {
    if (base != WIFI_EVENT) return;
    if (id == WIFI_EVENT_AP_STACONNECTED) {
        const auto* ev = static_cast<wifi_event_ap_staconnected_t*>(data);
        ESP_LOGI(TAG, "client joined: t=%ums aid=%u " MACSTR,
                 now_ms(), ev->aid, MAC2STR(ev->mac));
        if (const auto cb = s_client_event_cb.load()) cb(ev->mac, true, 0);
    } else if (id == WIFI_EVENT_AP_STADISCONNECTED) {
        const auto* ev = static_cast<wifi_event_ap_stadisconnected_t*>(data);
        ESP_LOGI(TAG, "client left:   t=%ums aid=%u reason=%u " MACSTR,
                 now_ms(), ev->aid, ev->reason, MAC2STR(ev->mac));
        if (const auto cb = s_client_event_cb.load()) cb(ev->mac, false, ev->reason);
    }
}

void on_ip_event(void* /*arg*/, esp_event_base_t base, int32_t id, void* data) {
    if (base != IP_EVENT) return;
    if (id == IP_EVENT_ASSIGNED_IP_TO_CLIENT) {
        const auto* ev = static_cast<ip_event_assigned_ip_to_client_t*>(data);
        ESP_LOGI(TAG, "client got ip: t=%ums " IPSTR " " MACSTR,
                 now_ms(), IP2STR(&ev->ip), MAC2STR(ev->mac));
    }
}

void ensure_nvs() {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
}

}  // namespace

void start(const Config& cfg) {
    ensure_nvs();

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_ap();

    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                        &on_wifi_event, nullptr, nullptr));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_ASSIGNED_IP_TO_CLIENT,
                                                        &on_ip_event, nullptr, nullptr));

    wifi_config_t wcfg = {};
    std::strncpy(reinterpret_cast<char*>(wcfg.ap.ssid), cfg.ssid.c_str(),
                 sizeof(wcfg.ap.ssid) - 1);
    wcfg.ap.ssid_len       = static_cast<uint8_t>(cfg.ssid.size());
    wcfg.ap.channel        = cfg.channel;
    wcfg.ap.max_connection = cfg.max_connection;
    wcfg.ap.beacon_interval = 100;

    if (cfg.open_auth || cfg.password.empty()) {
        wcfg.ap.authmode = WIFI_AUTH_OPEN;
    } else {
        wcfg.ap.authmode = WIFI_AUTH_WPA2_PSK;
        std::strncpy(reinterpret_cast<char*>(wcfg.ap.password), cfg.password.c_str(),
                     sizeof(wcfg.ap.password) - 1);
    }

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wcfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    // WIFI_PS_NONE keeps the AP transmit path live across DTIM windows so a
    // unicast DHCPOFFER doesn't get clipped by modem-sleep while BLE coex is
    // claiming radio time. Bridge is bus-powered, no power saving needed.
    // Without this, Windows clients intermittently strand on APIPA until
    // ipconfig /renew triggers a fresh DISCOVER.
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));

    s_current_ssid = cfg.ssid;
    s_started.store(true, std::memory_order_release);

    ESP_LOGI(TAG, "AP up: ssid='%s' channel=%u auth=%s max_clients=%u",
             cfg.ssid.c_str(), cfg.channel,
             cfg.open_auth ? "open" : "WPA2-PSK", cfg.max_connection);
}

const std::string& current_ssid() { return s_current_ssid; }

bool started() { return s_started.load(std::memory_order_acquire); }

unsigned current_clients() {
    wifi_sta_list_t sta{};
    // Returns ESP_ERR_WIFI_NOT_STARTED before start(); treat as zero clients.
    if (esp_wifi_ap_get_sta_list(&sta) != ESP_OK) return 0;
    return static_cast<unsigned>(sta.num);
}

unsigned client_rssi(ClientRssi* out, std::size_t max) {
    wifi_sta_list_t sta{};
    if (esp_wifi_ap_get_sta_list(&sta) != ESP_OK) return 0;
    const std::size_t n = std::min(static_cast<std::size_t>(sta.num), max);
    for (std::size_t i = 0; i < n; ++i) {
        std::memcpy(out[i].mac, sta.sta[i].mac, sizeof(out[i].mac));
        out[i].rssi = sta.sta[i].rssi;
    }
    return static_cast<unsigned>(n);
}

void set_client_event_callback(ClientEventCallback cb) { s_client_event_cb.store(cb); }

}  // namespace wifi_ap
