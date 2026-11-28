#include "flarm_session/coord.hpp"

#include <cmath>
#include <cstdio>

namespace flarm_session {

namespace {

bool is_digit(char c) { return c >= '0' && c <= '9'; }

// Extract an unsigned integer from a fixed-width digit run. Returns -1 on any
// non-digit. Callers check length first.
long parse_digits(std::string_view s) {
    long v = 0;
    for (char c : s) {
        if (!is_digit(c)) return -1;
        v = v * 10 + (c - '0');
    }
    return v;
}

// Round a nonneg decimal-degree value to the DDMMmmm triple.
// Returns {deg, min_thousandths} where min_thousandths is the integer
// count of 1/1000-minute units in [0, 60000). Handles the carry case where
// rounding pushes min_thousandths to 60000 (bumps degrees, resets minutes).
struct DegMin {
    int  deg = 0;
    int  min_thousandths = 0;
};
DegMin split_abs(double abs_deg) {
    DegMin r;
    r.deg = static_cast<int>(abs_deg);
    const double frac_min = (abs_deg - r.deg) * 60.0;
    r.min_thousandths = static_cast<int>(std::lround(frac_min * 1000.0));
    if (r.min_thousandths >= 60000) {
        r.min_thousandths -= 60000;
        ++r.deg;
    }
    return r;
}

}  // namespace

std::string lat_deg_to_flarm(double deg) {
    if (deg < -90.0 || deg > 90.0) return {};
    const char hemi = (deg < 0) ? 'S' : 'N';
    const auto r = split_abs(std::fabs(deg));
    if (r.deg > 90) return {};  // rounding edge at the pole
    // Buffer oversized to silence GCC's worst-case format-truncation warning;
    // split_abs() keeps r.deg in [0, 90] and min_thousandths in [0, 59999].
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%02d%02d%03d%c",
                  r.deg, r.min_thousandths / 1000, r.min_thousandths % 1000, hemi);
    return buf;
}

std::string lon_deg_to_flarm(double deg) {
    if (deg < -180.0 || deg > 180.0) return {};
    const char hemi = (deg < 0) ? 'W' : 'E';
    const auto r = split_abs(std::fabs(deg));
    if (r.deg > 180) return {};
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%03d%02d%03d%c",
                  r.deg, r.min_thousandths / 1000, r.min_thousandths % 1000, hemi);
    return buf;
}

std::optional<double> flarm_to_lat_deg(std::string_view s) {
    if (s.size() != 8) return std::nullopt;
    const char hemi = s.back();
    if (hemi != 'N' && hemi != 'S') return std::nullopt;
    const long dd = parse_digits(s.substr(0, 2));
    const long mm = parse_digits(s.substr(2, 2));
    const long thou = parse_digits(s.substr(4, 3));
    if (dd < 0 || mm < 0 || thou < 0) return std::nullopt;
    if (dd > 90 || mm >= 60) return std::nullopt;
    double v = dd + (mm + thou / 1000.0) / 60.0;
    if (hemi == 'S') v = -v;
    return v;
}

std::optional<double> flarm_to_lon_deg(std::string_view s) {
    if (s.size() != 9) return std::nullopt;
    const char hemi = s.back();
    if (hemi != 'E' && hemi != 'W') return std::nullopt;
    const long dd = parse_digits(s.substr(0, 3));
    const long mm = parse_digits(s.substr(3, 2));
    const long thou = parse_digits(s.substr(5, 3));
    if (dd < 0 || mm < 0 || thou < 0) return std::nullopt;
    if (dd > 180 || mm >= 60) return std::nullopt;
    double v = dd + (mm + thou / 1000.0) / 60.0;
    if (hemi == 'W') v = -v;
    return v;
}

}  // namespace flarm_session
