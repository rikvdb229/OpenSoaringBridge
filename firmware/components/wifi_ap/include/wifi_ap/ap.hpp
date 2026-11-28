#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace wifi_ap {

struct Config {
    std::string ssid           = "OpenSoaringBridge";  // base; app_main appends a MAC suffix when no pilot override
    // ≥ 8 chars for WPA2-PSK. app_main replaces it with the unit's own
    // password (config_store::unit_password()); this value is only used when
    // NVS does not work at all, so the AP is never open by accident.
    std::string password       = "glider123";
    std::uint8_t channel       = 6;
    std::uint8_t max_connection = 4;
    bool        open_auth      = false;         // true = open AP (captive-portal mode)
};

// The unit's own network name: "OpenSoaringBridge-" + the last two bytes of
// the softAP MAC, e.g. "OpenSoaringBridge-8D3A". Used when no name has been
// set, and printed on the unit's label. Reads eFuse; safe before start().
std::string default_ssid();

// Initialises NVS, TCP/IP stack, event loop, and WiFi AP with the given
// config. Blocks until WiFi is started. Safe to call once per boot.
void start(const Config& cfg);

// SSID currently being advertised, or empty string before start() has run.
// Used by the HTTP config handler so the Device view shows the actually-
// active SSID rather than a compile-time guess.
const std::string& current_ssid();

// True once start() has brought the AP up. Safe to call from any task (the
// status-LED task polls it); current_ssid() is not.
bool started();

// Number of stations currently associated to the AP (0..max_connection).
// Used by the HTTP config handler for the Device view's clients count
// (distinct from the TCP:2000 client count in /api/status).
unsigned current_clients();

struct ClientRssi {
    std::uint8_t mac[6];
    std::int8_t  rssi;  // the driver's running average; 0 until the first frame
};

// Fills `out` with up to `max` associated stations and returns how many. The
// driver only updates a station's RSSI when a frame arrives from it, so a
// silent client keeps its last value.
unsigned client_rssi(ClientRssi* out, std::size_t max);

// Called from the WiFi event task on each station join and leave. `reason` is
// the 802.11 reason code on a leave, 0 on a join. Pass nullptr to clear it.
using ClientEventCallback = void (*)(const std::uint8_t* mac, bool joined, std::uint16_t reason);
void set_client_event_callback(ClientEventCallback cb);

}  // namespace wifi_ap
