#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

// Pure NMEA sentence parsers for the passive telemetry observer. No I/O, no
// FreeRTOS, no globals — the whole file is host-testable with sample
// fixtures. Lines passed in here have already been checksum-validated and
// stripped of \r\n by nmea::LineReader; we accept the leading '$' and an
// optional '*CS' trailer.

namespace telemetry {

// $PFLAU — surrounding traffic summary.
// Layout: $PFLAU,<rx>,<tx>,<gps>,<power>,<alarm>,<rel_bearing>,<alarm_type>,
//                 <rel_vertical>,<rel_distance>,<id>[,<optional>...]*CS
struct PflauFields {
    int rx            = 0;   // number of devices in range (0..)
    int tx            = 0;   // 0 = not transmitting, 1 = transmitting
    int gps           = 0;   // 0 = no fix, 1 = 3D fix, 2 = 2D fix, 3 = ground-locked
    int power         = 0;   // 0 = no power / low, 1 = ok
    int alarm_level   = 0;   // 0..3
};
std::optional<PflauFields> parse_pflau(std::string_view line);

// $GPGGA — fix + altitude (WGS84, meters).
// Layout: $GPGGA,<UTC>,<lat>,<N/S>,<lon>,<E/W>,<fix>,<sats>,<hdop>,
//                 <alt>,M,<geoidsep>,M,...*CS
struct GpggaFields {
    int    fix_quality = 0;    // 0 = invalid, 1 = GPS fix, 2 = DGPS, ...
    int    sats        = 0;
    double hdop        = 99.99;
    double lat_deg     = 0.0;  // signed decimal degrees; 0 if unavailable
    double lon_deg     = 0.0;
    double alt_m       = 0.0;  // WGS84 altitude in metres
    bool   has_position = false;
    bool   has_altitude = false;
};
std::optional<GpggaFields> parse_gpgga(std::string_view line);

// $PFLAV — FLARM firmware / hardware version.
// Layout: $PFLAV,A,<hw>,<sw>,<obst>*CS
// `hw` is a dotted string; `hw_major` is the integer before the first '.'.
// Major versions 1-3 are Classic, 4+ is PowerFLARM family (per FLARM DPF).
struct PflavFields {
    std::string hw;           // e.g. "3.0", "4.02"
    std::string sw;           // e.g. "7.4.3"
    std::string obst;         // obstacle-database version (may be empty)
    int         hw_major = 0; // 0 = unknown
};
std::optional<PflavFields> parse_pflav(std::string_view line);

// $GPRMC — minimum recommended GPS data.
// Layout: $GPRMC,<UTC>,<status A|V>,<lat>,<N/S>,<lon>,<E/W>,<gs_kt>,<track>,
//                 <date>,<magvar>,<E/W>[,<mode>]*CS
struct GprmcFields {
    bool   active     = false;   // A = valid, V = warning
    double lat_deg    = 0.0;
    double lon_deg    = 0.0;
    double gs_knots   = 0.0;
    double track_deg  = 0.0;
    std::string utc_time;        // "HHMMSS" (no fractional)
    std::string utc_date;        // "DDMMYY"
};
std::optional<GprmcFields> parse_gprmc(std::string_view line);

// $GPRMB — recommended minimum navigation info to an active waypoint.
// Layout: $GPRMB,<status A|V>,<xte>,<L|R>,<orig_id>,<dest_id>,<dest_lat>,<N|S>,
//                 <dest_lon>,<E|W>,<range_nm>,<bearing_deg_true>,<closing_kt>,
//                 <arrival A|V>[,<mode>]*CS
// Only the top-of-structure flags + destination id + bearing/range are carried
// forward today (rmb_arbiter doesn't route the whole thing — it just needs to
// know whether the line is an "A" (active) target with a usable bearing so it
// can distinguish a real overriding source from a noisy V-status babbler).
struct GprmbFields {
    bool        active          = false;  // A = valid, V = warning
    std::string dest_id;                   // destination waypoint id
    double      bearing_deg     = 0.0;    // true bearing to dest, 0..360
    double      range_nm        = 0.0;    // distance to dest in NM
    bool        has_bearing     = false;
    bool        has_range       = false;
};
std::optional<GprmbFields> parse_gprmb(std::string_view line);

}  // namespace telemetry
