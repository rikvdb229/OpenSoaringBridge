#pragma once

#include <string>
#include <string_view>

#include "telemetry/live_state.hpp"

// Bridge-computed navigation output. The LX160 (and similar slave
// instruments with no waypoint-select UI) want $GPRMB to display bearing
// and distance-to-go to a pre-configured target. Our bridge owns the
// target and computes $GPRMB every ~1 s from the current FLARM-supplied
// GPS fix.
//
// All the math here is pure / FreeRTOS-free and host-testable. Callers
// on-device drive it from a periodic task.

namespace telemetry {

struct NavTarget {
    std::string name;          // 1..12 chars, NMEA-safe (no commas, no *, no \r\n)
    double      lat_deg = 0.0;
    double      lon_deg = 0.0;
    bool        active  = false;
};

// Great-circle initial bearing (degrees true, 0..360) from A to B.
double bearing_deg(double lat1_deg, double lon1_deg,
                   double lat2_deg, double lon2_deg);

// Great-circle distance in nautical miles (haversine).
double distance_nm(double lat1_deg, double lon1_deg,
                   double lat2_deg, double lon2_deg);

// Build a $GPRMB body suitable for passing to send_nmea() — leading '$' is
// included, trailing '*XX\r\n' is NOT (the caller's framing layer adds
// checksum + CRLF when it goes to the wire).
//
// Fields populated per NMEA 0183:
//   status A  (active) whenever target.active && pos has a fix
//   status V  (void)   otherwise -> also returns V sentence with empty data
//
// Cross-track (XTE) is always emitted as 0.0, L — we don't track an "origin"
// leg, just a single go-to. Closing speed = gs*cos(bearing-track); if gs is
// unknown the field is left empty.
//
// Returns empty string if the target is inactive or the live state has no
// fix — caller may still want to emit an all-void $GPRMB for liveness;
// pass force_void=true to get that. Default: silent.
std::string build_gprmb(const LiveState& pos,
                        const NavTarget& target,
                        bool force_void = false);

// The live state keeps the last position for ever. A Goto computed from it
// stays "valid" with a frozen distance when the FLARM stops sending: during a
// flight download, or with a failed FLARM or cable in flight (bench
// 2026-11-23: an LX160 showed 32.4 km through a 50 s gap). Returns `pos` with
// the fix cleared when the last GGA is older than `max_age_us`, so
// build_gprmb() then gives the void sentence.
inline constexpr std::int64_t kPositionMaxAgeUs = 5'000'000;
LiveState drop_stale_fix(LiveState pos, std::int64_t now_us,
                         std::int64_t max_age_us = kPositionMaxAgeUs);

// Thread-safe global target store. The HTTP handler updates via set_target();
// the 1 Hz emitter task reads via get_target(). Snapshot-by-value so no
// external locking required.
void      set_target(const NavTarget& t);
NavTarget get_target();

}  // namespace telemetry
