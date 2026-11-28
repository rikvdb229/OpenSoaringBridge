#include "nmea/c_record.hpp"

#include <cctype>

namespace nmea {

namespace {

bool all_digits(std::string_view s) {
    for (char c : s) {
        if (c < '0' || c > '9') return false;
    }
    return !s.empty();
}

// "DDMMmmm" → decimal degrees. mmm is decimal minutes scaled by 1000.
// `deg_digits` is 2 for latitude, 3 for longitude.
std::optional<double> ddmm_to_decimal(std::string_view s, std::size_t deg_digits) {
    // Total width = deg_digits (degrees) + 2 (whole minutes) + 3 (decimal minutes).
    const std::size_t expected = deg_digits + 5;
    if (s.size() != expected || !all_digits(s)) return std::nullopt;

    double degrees = 0.0;
    for (std::size_t i = 0; i < deg_digits; ++i) {
        degrees = degrees * 10.0 + (s[i] - '0');
    }
    double minutes_int = 0.0;
    for (std::size_t i = deg_digits; i < deg_digits + 2; ++i) {
        minutes_int = minutes_int * 10.0 + (s[i] - '0');
    }
    double minutes_frac = 0.0;
    for (std::size_t i = deg_digits + 2; i < expected; ++i) {
        minutes_frac = minutes_frac * 10.0 + (s[i] - '0');
    }
    const double minutes = minutes_int + minutes_frac / 1000.0;
    if (minutes >= 60.0) return std::nullopt;  // illegal minutes value
    return degrees + minutes / 60.0;
}

}  // namespace

std::optional<CRecordWp> parse_c_record(std::string_view line) {
    // Trim leading whitespace.
    while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) {
        line.remove_prefix(1);
    }
    // Trim trailing CR/LF.
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
        line.remove_suffix(1);
    }

    // Must start with 'C' or 'c' followed by 7 lat digits, N/S, 8 lon digits, E/W.
    // Minimum length up through the E/W: 1 + 7 + 1 + 8 + 1 = 18.
    if (line.size() < 18) return std::nullopt;
    if (line[0] != 'C' && line[0] != 'c') return std::nullopt;

    const auto lat_dd = ddmm_to_decimal(line.substr(1, 7), 2);
    if (!lat_dd) return std::nullopt;

    const char ns = line[8];
    if (ns != 'N' && ns != 'S') return std::nullopt;

    const auto lon_dd = ddmm_to_decimal(line.substr(9, 8), 3);
    if (!lon_dd) return std::nullopt;

    const char ew = line[17];
    if (ew != 'E' && ew != 'W') return std::nullopt;

    CRecordWp wp;
    wp.lat = (ns == 'S') ? -*lat_dd :  *lat_dd;
    wp.lon = (ew == 'W') ? -*lon_dd :  *lon_dd;

    // Name: everything after the E/W letter, with a single optional
    // separator (comma or space) trimmed off the front.
    std::string_view tail = line.substr(18);
    if (!tail.empty() && (tail.front() == ',' || tail.front() == ' ')) {
        tail.remove_prefix(1);
    }
    // Trim trailing whitespace from the name.
    while (!tail.empty() && (tail.back() == ' ' || tail.back() == '\t')) {
        tail.remove_suffix(1);
    }
    wp.name.assign(tail);
    return wp;
}

std::optional<CTaskHeader> parse_c_task_header(std::string_view line) {
    while (!line.empty() && (line.front() == ' ' || line.front() == '\t')) {
        line.remove_prefix(1);
    }
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
        line.remove_suffix(1);
    }
    // Need at least C + 24 digits (description can be empty).
    if (line.size() < 1 + 24) return std::nullopt;
    if (line[0] != 'C' && line[0] != 'c') return std::nullopt;
    if (!all_digits(line.substr(1, 24))) return std::nullopt;

    CTaskHeader hdr;
    std::string_view desc = line.substr(1 + 24);
    while (!desc.empty() && (desc.back() == ' ' || desc.back() == '\t')) {
        desc.remove_suffix(1);
    }
    hdr.description.assign(desc);
    return hdr;
}

}  // namespace nmea
