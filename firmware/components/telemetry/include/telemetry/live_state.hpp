#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>

#include "telemetry/flight_phase.hpp"
#include "telemetry/parsers.hpp"

// Passive observer that watches the NMEA stream the router emits, updates a
// LiveState snapshot, and exposes it to the rest of the firmware. Used by:
//   - GET /api/status  (current values)
//   - GET /api/status  "link" field — computed from last_line_us to correctly
//     distinguish "FLARM attached and streaming NMEA" from "no FLARM on the
//     wire" (the banner bug seen on the DevKit-only smoke test)
//   - Future Phase W2 traffic table (also lives here)
//
// Host-testable: we deliberately avoid FreeRTOS primitives. On-device
// consumers serialize through a SemaphoreHandle_t owned by the HTTP handler
// if they need a coherent multi-field snapshot — individual fields are
// small-enough atomic reads for the common poll case.

namespace telemetry {

struct LiveState {
    // GPS (from GGA/RMC).
    int    gps_fix_quality = 0;       // 0=none, 1=GPS, 2=DGPS
    int    gps_sats        = 0;
    double gps_hdop        = 99.99;
    double lat_deg         = 0.0;     // 0.0 while unlocked
    double lon_deg         = 0.0;
    double alt_m           = 0.0;     // WGS84
    double track_deg       = 0.0;
    double gs_knots        = 0.0;
    // FLARM (from PFLAU).
    int    pflau_alarm     = 0;       // 0..3
    int    pflau_rx_count  = 0;       // number of devices heard
    int    pflau_tx        = 0;       // 0 = off, 1 = transmitting
    int    pflau_power_ok  = 0;
    // Device identity (from PFLAV). hw_major=0 until first PFLAV seen.
    // 1-3 = Classic family (MSG_EXIT triggers 35-50 s reboot),
    // 4+  = PowerFLARM family (MSG_EXIT is sub-second / no reboot).
    int          hw_major       = 0;
    std::string  hw_version;          // raw "3.0", "4.02", ...
    std::string  sw_version;          // raw "7.4.3", ...
    // GPS-side UTC stamp from $GPRMC (only populated while RMC is "active").
    // Used by the SD mirror to build human-readable IGC filenames; empty
    // string falls back to uptime-based naming.
    std::string  utc_date;            // "DDMMYY"
    std::string  utc_time;            // "HHMMSS" (no fractional)
    // Last 3 chars of FLARM serial number (PFLAC,A,SER,…). Used as the
    // SSS field in the FAI long-form IGC filename. Populated when the
    // capability probe (or any caller) reads SER and the response
    // crosses the router stream. Empty until first read; falls back to
    // "000" in the filename when missing.
    std::string  serial_3;
    // Full FLARM serial (PFLAC,A,SER,…). Used by the non-IGC SD-mirror
    // filename form (`YYYY-MM-DD-flarm-FULLSERIAL-NN.igc`) since Classic
    // FLARMs aren't FAI flight-recorder-certified and the 3-char SSS
    // field of the long-form convention isn't a registered FR identifier
    // for them. Empty until SER is read.
    std::string  serial_full;
    // FAI-registered IGC flight-recorder serial (PFLAC,R,IGCSER, FTD-014
    // §3.3.3). 3 alphanumeric chars on IGC-approved Classic FLARMs;
    // empty / unsupported on non-IGC Classics. When present, this is the
    // canonical SSS field of the FAI long-form IGC filename — preferred
    // over last-3-of-SER which isn't an FAI-registered identifier.
    std::string  igc_serial;
    // FLARM IGC capability — true when the CAP response from PFLAC,R,CAP
    // contains the "IGC" token (PowerFLARM / Atom UAV, etc.). Classic
    // FLARMs report only "OBST;SD;BARO" or similar and stay false. Drives
    // the IGC vs non-IGC filename convention; never written to the FLARM.
    bool         is_igc_certified = false;
    // Aggregate stream health.
    std::uint64_t  nmea_lines_total = 0;  // counts every line observed
    std::int64_t   last_line_us     = 0;  // esp_timer_get_time() of last line
    std::int64_t   last_pflau_us    = 0;
    std::int64_t   last_gpgga_us    = 0;
    // FLARM-side UART1 baud, populated once at boot from the auto-baud
    // sweep result. `flarm_baud_changed` is true iff the sweep had to
    // switch off the stored value — drives the "(auto-detected)" portal
    // suffix that only shows on the boot where the rate moved.
    int           flarm_baud_active   = 0;
    bool          flarm_baud_detected = false;
    bool          flarm_baud_changed  = false;
    // Takeoff / landing from GPS ground speed (FlightPhase). landed_ms is the
    // esp_timer ms when the bridge saw the glider stop; valid when landed.
    bool          airborne   = false;
    bool          landed     = false;
    std::int64_t  landed_ms  = 0;
};

// Link classification exposed to the UI. Computed from LiveState at read
// time rather than stored so policy changes (timeouts, priority rules) live
// in one place.
enum class LinkMode {
    Offline,  // nothing seen for > stale threshold
    Nmea,     // recent NMEA stream, FLARM talking
    Bincom,   // SessionManager reports a bincom session in progress
};

// State container with an internal mutex. on_line() runs on the router's RX
// task; readers (HTTP / WS broadcaster / nav emitter) are on other tasks, so
// concurrent access to LiveState's std::string fields without a lock is
// undefined behaviour. The mutex is taken on every read and write — cost is
// trivial (~50 NMEA lines/sec) and the API stays simple.
//
// state() returns LiveState by *value* (a snapshot) rather than a reference
// because returning a reference would let callers race the writer. Existing
// `const auto& s = tel.state()` callsites still work — the const ref binds
// to the returned rvalue and extends its lifetime.
class Telemetry {
public:
    // Feed one validated NMEA line. Mutates LiveState if it's a known
    // sentence; every call updates last_line_us and nmea_lines_total.
    void on_line(std::string_view line, std::int64_t now_us);

    LiveState state() const;

    // FlightPhase's airborne flag, without copying the whole state. Read on
    // every NMEA line to keep port_config::airborne() current.
    bool airborne() const;

    // Compute link classification. now_us and stale_us are caller-provided so
    // this is pure / test-friendly.
    //   - Offline: no line in last stale_us micros
    //   - Bincom:  bincom_in_progress = true (caller-supplied)
    //   - Nmea:    otherwise
    LinkMode classify_link(std::int64_t now_us,
                           bool bincom_in_progress,
                           std::int64_t stale_us = 3'000'000) const;

    // Explicit setter for fields that can't be derived from passive NMEA.
    // `$PFLAC,A,SER,…` and `$PFLAC,A,CAP,…` are only emitted as responses
    // to active queries; the router's pflac matcher consumes those lines
    // privately (router.cpp), so on_line() never sees them. Callers that
    // issue the query (e.g. capabilities probe) push the result here.
    void set_serial_3(std::string_view raw);     // last-3 chars
    void set_serial_full(std::string_view raw);  // full serial (Classic: 10-digit)
    void set_igc_serial(std::string_view raw);   // PFLAC IGCSER (FAI-registered)
    // Set whether the FLARM is FAI-IGC-certified, derived from PFLAC,R,CAP.
    void set_igc_certified(bool yes);
    // Snapshot the boot-time auto-baud sweep result for /api/status.
    void set_flarm_baud(int baud, bool detected, bool changed_from_stored);

    // Reset all state — used on router stop/restart (not common).
    void reset();

private:
    mutable std::mutex mu_;
    LiveState          state_{};
    FlightPhase        phase_{};
};

}  // namespace telemetry
