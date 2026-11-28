#pragma once

#include <cstdint>
#include <functional>
#include <string_view>

#include <esp_http_server.h>

#include "rmb_arbiter/arbiter.hpp"
#include "telemetry/live_state.hpp"

// Phase W1 — Layer 2. WebSocket fan-out on top of the existing
// esp_http_server instance. Delivers two topic streams to all connected
// browsers:
//
//   {"topic":"status","ts":<ms>,"data":{...LiveState snapshot...}}   2 Hz
//   {"topic":"nmea",  "ts":<ms>,"lines":["$...","$..."]}             2 Hz, batched
//
// Concurrent clients capped at Config::max_clients to bound RAM on a device
// that's also running a 4 MB-partition WiFi AP. When every slot is taken a
// new client replaces the longest-connected one: a client that lost WiFi
// keeps its slot until a send fails, and the page someone just opened is the
// one that needs data.
//
// Thread-safety:
//   - broadcast_nmea() is called from the router's flarm_rx task on the
//     hot UART read path. It must be fast and non-blocking — it only
//     enqueues the line into a bounded ring buffer.
//   - The network sends happen on one sender task, with non-blocking writes.

namespace ws_server {

struct Config {
    int  max_clients      = 4;
    int  status_push_ms   = 500;   // status push cadence
    int  nmea_flush_ms    = 500;   // NMEA ring flush cadence
    int  nmea_ring_size   = 200;   // max lines buffered; oldest dropped on overflow
    bool verbose_send_log = false; // per-frame INFO log; was on during the 2026-04 iPhone-Safari WS hunt — closed by the per-client fan-out + DDB-on-bridge work on 2026-05-03. Flip back on for any future flow-control investigation.
    // True while a bincom session holds UART1. The status frame must report
    // "BINCOM" then, exactly like GET /api/status; reporting "OFFLINE" made the
    // portal flap between offline and online every 10 s during a download,
    // greying out the Flights buttons and forcing a capability re-probe each
    // time (bench 2026-11-11). Empty = never in a session (tests).
    std::function<bool()> bincom_active;
};

// Register /ws on the given esp_http_server handle and start the periodic
// broadcaster task. Telemetry is snapshot-read each tick for the status
// frame; the arbiter (if non-null) is sampled for the rmb sub-block so the
// Navigation card's "what's actually streaming" banner updates sub-second.
// Safe to call once per boot; extra calls are ignored.
void attach(httpd_handle_t server,
            telemetry::Telemetry& tel,
            rmb_arbiter::Arbiter* arb,
            const Config& cfg = {});

// Call from the httpd close_fn, before the socket closes, so a client slot
// never outlives its socket. fd may be any session, WebSocket or not.
void on_session_closed(int fd);

// Queue one NMEA line for the next batched flush. The line should be the
// full sentence without trailing CRLF. Overflow drops the oldest line
// (we'd rather show the freshest data than hold on to stale).
void broadcast_nmea(std::string_view line);

// One-shot push of a fully-formed JSON payload (`{"topic":"...",...}`) to
// every connected client. Used by ddb_lookup to emit resolved DDB entries
// as they're discovered — bypasses the periodic broadcaster's ring/state
// model since these are sporadic, single-aircraft events. Safe to call
// from any task; the per-client send queues handle the rest.
void broadcast_ddb_payload(std::string_view payload);

// V3β.2 per-port NMEA monitor. Pushes one tagged line to every client as
// `{"topic":"mon","port":N,"dir":"rx|tx","line":"..."}`. port: 0=FLARM,
// 1=INSTR1, 2=INSTR2; tx=true means bridge→port. The Ports-tab monitor
// filters this stream client-side. Non-blocking (drop-oldest per client);
// called from the router's RX/TX taps, so it must stay cheap.
void broadcast_nmea_tagged(unsigned port, bool tx, std::string_view line);

// RF test snapshot, pushed as `{"topic":"rf","data":<json>}`. `json` is
// rf_test's snapshot, which is ASCII. No-op until a client is attached.
void broadcast_rf(std::string_view json);

// Diagnostics for /api/status or logs.
unsigned connected_clients();
unsigned long lines_queued_total();
unsigned long lines_dropped_total();
// Count of NMEA lines that contained at least one byte outside [0x09, 0x7E].
// Bumped per offending line, not per byte. iOS Safari closes a WS frame with
// invalid UTF-8 (RFC 6455 §5.6) — this counter is the trip-wire for that.
unsigned long non_ascii_seen_total();

}  // namespace ws_server
