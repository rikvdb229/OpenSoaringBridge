#include "telemetry/nav.hpp"

#include <cmath>
#include <cstdio>
#include <mutex>

namespace telemetry {

namespace {

constexpr double kPi      = 3.14159265358979323846;
constexpr double kDeg2Rad = kPi / 180.0;
constexpr double kRad2Deg = 180.0 / kPi;
constexpr double kEarthRadiusNm = 3440.065;  // WGS-84 mean, nautical miles

// Thread-safe target state. std::mutex works fine on ESP-IDF FreeRTOS.
std::mutex g_mu;
NavTarget  g_target;

// Format decimal degrees -> NMEA DDMM.mmmm / DDDMM.mmmm. Unlike the FLARM
// DDMMmmm format used in coord.cpp, standard NMEA uses a decimal point
// with 4 fractional minute digits. Writes to `out` and returns chars
// written (without trailing NUL). `lat` selects 2-digit degree field
// (latitude) vs 3-digit (longitude).
int format_dmm(char* out, std::size_t cap, double deg, bool lat) {
    const char hemi_pos = lat ? 'N' : 'E';
    const char hemi_neg = lat ? 'S' : 'W';
    const char hemi = deg < 0 ? hemi_neg : hemi_pos;
    const double ad = std::fabs(deg);
    const int    dd = static_cast<int>(ad);
    const double mm = (ad - dd) * 60.0;
    if (lat) return std::snprintf(out, cap, "%02d%07.4f,%c", dd, mm, hemi);
    else     return std::snprintf(out, cap, "%03d%07.4f,%c", dd, mm, hemi);
}

}  // namespace

double bearing_deg(double lat1_deg, double lon1_deg,
                   double lat2_deg, double lon2_deg) {
    const double la1 = lat1_deg * kDeg2Rad;
    const double la2 = lat2_deg * kDeg2Rad;
    const double dlo = (lon2_deg - lon1_deg) * kDeg2Rad;
    const double y = std::sin(dlo) * std::cos(la2);
    const double x = std::cos(la1) * std::sin(la2)
                   - std::sin(la1) * std::cos(la2) * std::cos(dlo);
    double brg = std::atan2(y, x) * kRad2Deg;
    if (brg < 0) brg += 360.0;
    return brg;
}

double distance_nm(double lat1_deg, double lon1_deg,
                   double lat2_deg, double lon2_deg) {
    const double la1 = lat1_deg * kDeg2Rad;
    const double la2 = lat2_deg * kDeg2Rad;
    const double dla = (lat2_deg - lat1_deg) * kDeg2Rad;
    const double dlo = (lon2_deg - lon1_deg) * kDeg2Rad;
    const double a = std::sin(dla / 2) * std::sin(dla / 2)
                   + std::cos(la1) * std::cos(la2)
                   * std::sin(dlo / 2) * std::sin(dlo / 2);
    const double c = 2 * std::atan2(std::sqrt(a), std::sqrt(1 - a));
    return kEarthRadiusNm * c;
}

LiveState drop_stale_fix(LiveState pos, std::int64_t now_us,
                         std::int64_t max_age_us) {
    if (pos.last_gpgga_us <= 0 || now_us - pos.last_gpgga_us > max_age_us) {
        pos.gps_fix_quality = 0;
        pos.gps_sats        = 0;
    }
    return pos;
}

std::string build_gprmb(const LiveState& pos,
                        const NavTarget& target,
                        bool force_void) {
    const bool has_fix = pos.gps_fix_quality > 0;
    const bool active  = target.active && has_fix;

    if (!active && !force_void) return std::string{};

    // When inactive we still produce a well-formed void sentence (status V,
    // all data fields empty) — some instruments need a continuous $GPRMB
    // stream to drive their nav display state machine.
    char buf[160];
    if (!active) {
        std::snprintf(buf, sizeof(buf),
                      "$GPRMB,V,,,,,,,,,,,,V,N");
        return buf;
    }

    const double brg   = bearing_deg(pos.lat_deg, pos.lon_deg,
                                     target.lat_deg, target.lon_deg);
    const double dist  = distance_nm(pos.lat_deg, pos.lon_deg,
                                     target.lat_deg, target.lon_deg);
    // Closing speed: component of ground-speed along the bearing to target.
    double close = 0.0;
    if (pos.gs_knots > 0.0) {
        const double track_err = (brg - pos.track_deg) * kDeg2Rad;
        close = pos.gs_knots * std::cos(track_err);
    }
    const char arrived = (dist < 0.01) ? 'A' : 'V';

    // NMEA caps distance at 999.9 NM in a 4-digit "%.1f" field.
    const double dist_capped = dist > 999.9 ? 999.9 : dist;

    // Name field must be NMEA-safe (no commas/stars). Trim to 12 chars.
    char safe_name[13] = {};
    {
        std::size_t n = 0;
        for (char c : target.name) {
            if (n >= sizeof(safe_name) - 1) break;
            if (c == ',' || c == '*' || c == '\r' || c == '\n') continue;
            safe_name[n++] = c;
        }
    }

    char lat_s[24];
    char lon_s[24];
    format_dmm(lat_s, sizeof(lat_s), target.lat_deg, true);
    format_dmm(lon_s, sizeof(lon_s), target.lon_deg, false);

    // $GPRMB,A,xte,xte_dir,wp_orig,wp_dest,dest_lat,N/S,dest_lon,E/W,
    //         range_nm,bearing_true,closing_kt,arrived_status,mode
    // We always emit xte=0.0 L (no cross-track tracking), origin empty.
    std::snprintf(buf, sizeof(buf),
        "$GPRMB,A,0.00,L,,%s,%s,%s,%.1f,%.1f,%.1f,%c,A",
        safe_name,
        lat_s,
        lon_s,
        dist_capped,
        brg,
        close,
        arrived);
    return buf;
}

void set_target(const NavTarget& t) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_target = t;
}

NavTarget get_target() {
    std::lock_guard<std::mutex> lk(g_mu);
    return g_target;
}

}  // namespace telemetry
