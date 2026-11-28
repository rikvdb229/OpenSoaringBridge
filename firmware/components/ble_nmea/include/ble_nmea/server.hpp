#pragma once

#include <cstdint>
#include <functional>
#include <string_view>

// Phase W9 — BLE-NMEA peripheral.
//
// Advertises the HM-10 "BLE Serial" service (UUID 0xFFE0) with a notify
// characteristic (0xFFE1). The service/characteristic UUIDs + framing
// convention (<=20-byte notifies of raw NMEA text, client reassembles on
// \r\n) match commodity FLARM BT links so apps that expect that shape —
// SeeYou Navigator, Oudie N, XCSoar Android BLE — connect without any
// per-app configuration. Protocol verified 2026-04-23 via live capture
// from a PowerFLARM BT link (tools/flarm-bt-report.txt).
//
// Usage:
//   ble_nmea::start(ble_nmea::Config{.device_name = "CFB-FLARM-01"});
//   // ... wire the same router line observer used by telemetry:
//   router.set_line_observer([](std::string_view line) {
//       ble_nmea::push_nmea_line(line);
//   });
//
// This component also owns a small mock-NMEA generator task used while no
// real FLARM is connected (DevKit-only smoke testing). Enable via the
// Config::mock_hz field; set to 0 to disable.

namespace ble_nmea {

struct Config {
    // BLE advertised name. Must contain "FLARM" for apps that filter by
    // name substring. Max 28 chars (fits in legacy advertising PDU).
    const char* device_name = "CFB-FLARM";

    // If > 0, a background task emits synthetic $GPGGA / $GPRMC / $PFLAU
    // every 1000/mock_hz ms so connected apps see movement without a real
    // FLARM wired. Leave 0 in production (telemetry observer feeds real data).
    int mock_hz = 0;

    // Optional: invoked with every synthetic line the mock generator emits.
    // Used to feed the same mock stream into `telemetry::Telemetry::on_line`
    // so /api/status + the $GPRMB nav emitter see a coherent GPS fix on the
    // DevKit (no real FLARM wired). Ignored when mock_hz == 0.
    std::function<void(std::string_view /*line*/)> mock_tap;

    // Optional: invoked for every complete `\r\n`-terminated line a
    // connected BLE client WRITEs to the 0xFFE1 characteristic. Leading
    // '$' kept; `\r\n` stripped. The bridge uses this to submit $GPRMB
    // sentences from phone-side nav apps into the rmb_arbiter.
    std::function<void(std::string_view /*line*/)> inbound_line_cb;
};

void start(const Config& cfg);

// Push one NMEA line to all subscribed BLE clients. Line must include the
// leading '$' but NOT the trailing \r\n — this function adds them. Safe to
// call from any task. No-op when no client is subscribed. Chunks to <= 20
// bytes per notify (default BLE MTU 23 - 3 header); larger MTUs are not
// yet negotiated.
void push_nmea_line(std::string_view line);

// Diagnostics.
unsigned active_connections();
// True once the connected client has enabled notifications on the data
// characteristic. Connected alone is not enough: nothing is sent until then.
bool subscribed();
unsigned long notifies_sent();

// Lines dropped because the internal tx queue was full. A non-zero value
// means the BLE link couldn't keep up with the producer rate (weak signal,
// many subscribed clients, or no client draining a stale queue). Visible
// via the HTTP /api/config endpoint so pilots can see if BLE is starving.
unsigned long drop_count();

// Reads the current RSSI of the active connection. False when no client is
// connected or the controller refused. On a true return the value can still be
// 127, HCI's "not available". Safe from any task, also when BLE never started.
bool read_rssi(std::int8_t& out);

// Called from the NimBLE host task on each connect and disconnect. `reason` is
// the NimBLE disconnect reason (0x200 + HCI code), 0 on a connect. Pass nullptr
// to clear it.
using LinkCallback = void (*)(bool connected, int reason);
void set_link_callback(LinkCallback cb);

// Colon-delimited BLE device address (e.g. "ac:a7:04:29:8d:3a"). Empty
// until the NimBLE host has synced and advertising is live. Used by the
// HTTP config endpoint for the Device view.
const char* device_address();

// Advertised name (Config::device_name passed to start()). Empty until
// start() has run.
const char* device_name();

}  // namespace ble_nmea
