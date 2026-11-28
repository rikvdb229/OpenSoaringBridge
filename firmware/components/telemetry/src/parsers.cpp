#include "telemetry/parsers.hpp"

#include <cstdlib>
#include <vector>

namespace telemetry {

namespace {

// Strip the leading '$', trailing '*CS', and any CR/LF. Returns empty view
// on malformed input (must start with '$').
std::string_view strip_frame(std::string_view line) {
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
        line.remove_suffix(1);
    }
    if (line.empty() || line.front() != '$') return {};
    line.remove_prefix(1);
    const auto star = line.rfind('*');
    if (star != std::string_view::npos) line = line.substr(0, star);
    return line;
}

// Split a comma-separated body into fields. Empty fields (",,") produce
// empty strings in the result — important because NMEA uses empty to mean
// "no value" for optional fields.
std::vector<std::string_view> split_fields(std::string_view body) {
    std::vector<std::string_view> out;
    std::size_t start = 0;
    for (std::size_t i = 0; i <= body.size(); ++i) {
        if (i == body.size() || body[i] == ',') {
            out.push_back(body.substr(start, i - start));
            start = i + 1;
        }
    }
    return out;
}

bool parse_int(std::string_view s, int& out) {
    if (s.empty()) return false;
    std::string tmp(s);
    char* end = nullptr;
    const long v = std::strtol(tmp.c_str(), &end, 10);
    if (end == tmp.c_str()) return false;
    out = static_cast<int>(v);
    return true;
}

bool parse_double(std::string_view s, double& out) {
    if (s.empty()) return false;
    std::string tmp(s);
    char* end = nullptr;
    const double v = std::strtod(tmp.c_str(), &end);
    if (end == tmp.c_str()) return false;
    out = v;
    return true;
}

// NMEA degree-minutes format: DDMM.mmmm (lat) / DDDMM.mmmm (lon). The degree
// digit count isn't fixed — we infer from the position of the decimal point:
// everything before the last two integer digits is degrees, the rest is
// minutes. Returns 0 on parse failure; callers gate on the 'has_position'
// flag instead of inspecting zero.
double dmm_to_decimal(std::string_view s, char hemi) {
    if (s.empty()) return 0.0;
    const auto dot = s.find('.');
    // Minutes always occupies exactly two digits before the decimal point.
    // Fewer than 2 leading digits means no degrees component — treat as zero.
    std::size_t deg_chars = 0;
    if (dot != std::string_view::npos && dot >= 2) deg_chars = dot - 2;
    else if (dot == std::string_view::npos && s.size() >= 2) deg_chars = s.size() - 2;
    else return 0.0;
    double deg = 0.0;
    double min = 0.0;
    if (!parse_double(s.substr(0, deg_chars), deg)) return 0.0;
    if (!parse_double(s.substr(deg_chars), min))    return 0.0;
    double v = deg + min / 60.0;
    if (hemi == 'S' || hemi == 'W') v = -v;
    return v;
}

bool talker_matches(std::string_view talker, std::string_view expected_suffix) {
    // Most devices talk as $GP...; some FLARMs emit $GN... (multi-GNSS). We
    // accept any two-char prefix followed by the expected 3-char sentence.
    if (expected_suffix.size() == 3 && talker.size() == 5) {
        return talker.substr(2) == expected_suffix;
    }
    return talker == expected_suffix;
}

}  // namespace

std::optional<PflauFields> parse_pflau(std::string_view line) {
    const auto body = strip_frame(line);
    if (body.empty()) return std::nullopt;
    const auto f = split_fields(body);
    if (f.size() < 6 || f[0] != "PFLAU") return std::nullopt;

    PflauFields out;
    (void)parse_int(f[1], out.rx);
    (void)parse_int(f[2], out.tx);
    (void)parse_int(f[3], out.gps);
    (void)parse_int(f[4], out.power);
    (void)parse_int(f[5], out.alarm_level);
    return out;
}

std::optional<PflavFields> parse_pflav(std::string_view line) {
    const auto body = strip_frame(line);
    if (body.empty()) return std::nullopt;
    const auto f = split_fields(body);
    if (f.size() < 3 || f[0] != "PFLAV") return std::nullopt;

    PflavFields out;
    out.hw = std::string(f[2]);
    if (f.size() > 3) out.sw   = std::string(f[3]);
    if (f.size() > 4) out.obst = std::string(f[4]);
    if (!out.hw.empty()) {
        int m = 0;
        if (parse_int(std::string_view(out.hw).substr(0, out.hw.find('.')), m)) {
            out.hw_major = m;
        }
    }
    return out;
}

std::optional<GpggaFields> parse_gpgga(std::string_view line) {
    const auto body = strip_frame(line);
    if (body.empty()) return std::nullopt;
    const auto f = split_fields(body);
    if (f.size() < 10) return std::nullopt;
    if (!talker_matches(f[0], "GGA")) return std::nullopt;

    GpggaFields out;
    if (f.size() > 6) (void)parse_int(f[6], out.fix_quality);
    if (f.size() > 7) (void)parse_int(f[7], out.sats);
    if (f.size() > 8) (void)parse_double(f[8], out.hdop);

    // Position fields 2..5: lat, N/S, lon, E/W. Only populate when the fix
    // is valid — a no-fix GGA usually has empty lat/lon fields but some
    // devices emit stale values, so we also gate on fix_quality > 0.
    if (out.fix_quality > 0 && f.size() > 5 &&
        !f[2].empty() && !f[4].empty() && !f[3].empty() && !f[5].empty()) {
        out.lat_deg = dmm_to_decimal(f[2], f[3][0]);
        out.lon_deg = dmm_to_decimal(f[4], f[5][0]);
        out.has_position = true;
    }
    if (f.size() > 9 && !f[9].empty()) {
        double alt = 0.0;
        if (parse_double(f[9], alt)) {
            out.alt_m        = alt;
            out.has_altitude = true;
        }
    }
    return out;
}

std::optional<GprmcFields> parse_gprmc(std::string_view line) {
    const auto body = strip_frame(line);
    if (body.empty()) return std::nullopt;
    const auto f = split_fields(body);
    if (f.size() < 10) return std::nullopt;
    if (!talker_matches(f[0], "RMC")) return std::nullopt;

    GprmcFields out;
    out.utc_time = std::string(f[1]);
    out.active   = !f[2].empty() && f[2][0] == 'A';
    if (out.active && !f[3].empty() && !f[5].empty() && !f[4].empty() && !f[6].empty()) {
        out.lat_deg = dmm_to_decimal(f[3], f[4][0]);
        out.lon_deg = dmm_to_decimal(f[5], f[6][0]);
    }
    (void)parse_double(f[7], out.gs_knots);
    (void)parse_double(f[8], out.track_deg);
    out.utc_date = std::string(f[9]);
    return out;
}

std::optional<GprmbFields> parse_gprmb(std::string_view line) {
    const auto body = strip_frame(line);
    if (body.empty()) return std::nullopt;
    const auto f = split_fields(body);
    // Minimum field count covers up through bearing (index 11). Closing
    // velocity / arrival flag / mode beyond that are optional for us.
    if (f.size() < 12) return std::nullopt;
    if (!talker_matches(f[0], "RMB")) return std::nullopt;

    GprmbFields out;
    out.active  = !f[1].empty() && f[1][0] == 'A';
    out.dest_id = std::string(f[5]);
    double r = 0.0;
    if (parse_double(f[10], r)) {
        out.range_nm  = r;
        out.has_range = true;
    }
    double b = 0.0;
    if (parse_double(f[11], b)) {
        out.bearing_deg = b;
        out.has_bearing = true;
    }
    return out;
}

}  // namespace telemetry
