#pragma once

#include <functional>
#include <string>
#include <string_view>

// RF test mode: the cockpit range test that decides between the WROOM-1 and
// WROOM-1U modules. Samples the RSSI of every WiFi client and the BLE link
// once a second from boot, so the worst figure does not depend on anyone
// watching the portal, and counts dropouts per client. Portal: More > RF test,
// fed by GET /api/rf and the `rf` WebSocket topic.
//
// The dummy NMEA stream is for a bench or cockpit with no FLARM. It is held in
// RAM only and is off after every boot, so a forgotten test can never survive
// into a flight. It goes to the FLARM TCP port and BLE and nowhere else: it
// does not pass the router, so telemetry, the nav emitter and the instrument
// UARTs never see the fake position.

namespace rf_test {

struct Config {
    // Sends one dummy `$...*CS` sentence to the phone-facing sinks.
    std::function<void(std::string_view)> stream_line;
    // True while real FLARM NMEA is arriving. Blocks the dummy stream.
    std::function<bool()> real_nmea_active;
    // Receives the to_json() snapshot once a second.
    std::function<void(const std::string&)> publish;
    bool ble_enabled = false;
};

// Call after wifi_ap::start() and ble_nmea::start().
void start(const Config& cfg);

// Current snapshot, see logic.hpp to_json().
std::string snapshot_json();

// Clears the worst / average / dropout counters.
void reset();

// Turns the dummy stream on or off. Returns false if real NMEA refused it.
bool set_stream(bool on);

}  // namespace rf_test
