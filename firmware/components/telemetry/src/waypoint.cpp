#include "telemetry/waypoint.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <utility>

namespace telemetry {

namespace {

std::string_view first_nonempty_line(std::string_view text) {
    if (text.size() >= 3 && text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
    while (!text.empty()) {
        auto nl = text.find('\n');
        std::string_view line = (nl == std::string_view::npos) ? text : text.substr(0, nl);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
            line.remove_suffix(1);
        std::size_t lead = 0;
        while (lead < line.size() && (line[lead] == ' ' || line[lead] == '\t')) ++lead;
        line.remove_prefix(lead);
        if (!line.empty()) return line;
        if (nl == std::string_view::npos) break;
        text.remove_prefix(nl + 1);
    }
    return {};
}

bool icontains_at_start(std::string_view hay, std::string_view needle) {
    if (hay.size() < needle.size()) return false;
    for (std::size_t i = 0; i < needle.size(); ++i) {
        char a = static_cast<char>(std::tolower(static_cast<unsigned char>(hay[i])));
        char b = static_cast<char>(std::tolower(static_cast<unsigned char>(needle[i])));
        if (a != b) return false;
    }
    return true;
}

int count_commas(std::string_view s) {
    return static_cast<int>(std::count(s.begin(), s.end(), ','));
}

std::vector<std::string> split_csv_line(std::string_view line) {
    std::vector<std::string> out;
    std::string cur;
    bool in_quotes = false;
    for (char c : line) {
        if (c == '"') { in_quotes = !in_quotes; continue; }
        if (c == ',' && !in_quotes) { out.push_back(std::move(cur)); cur.clear(); continue; }
        cur.push_back(c);
    }
    out.push_back(std::move(cur));
    return out;
}

std::optional<double> cup_lat(std::string_view s) {
    // ddmm.mmm[NS]
    if (s.size() < 6) return std::nullopt;
    char hemi = static_cast<char>(std::toupper(static_cast<unsigned char>(s.back())));
    if (hemi != 'N' && hemi != 'S') return std::nullopt;
    s.remove_suffix(1);
    if (s.size() < 4) return std::nullopt;
    int dd = 0;
    if (auto [p, ec] = std::from_chars(s.data(), s.data() + 2, dd); ec != std::errc{})
        return std::nullopt;
    auto rest = std::string(s.substr(2));
    char* end = nullptr;
    double mm = std::strtod(rest.c_str(), &end);
    if (end == rest.c_str()) return std::nullopt;
    double v = dd + mm / 60.0;
    if (hemi == 'S') v = -v;
    return v;
}

std::optional<double> cup_lon(std::string_view s) {
    // dddmm.mmm[EW]
    if (s.size() < 7) return std::nullopt;
    char hemi = static_cast<char>(std::toupper(static_cast<unsigned char>(s.back())));
    if (hemi != 'E' && hemi != 'W') return std::nullopt;
    s.remove_suffix(1);
    int dd = 0;
    if (auto [p, ec] = std::from_chars(s.data(), s.data() + 3, dd); ec != std::errc{})
        return std::nullopt;
    auto rest = std::string(s.substr(3));
    char* end = nullptr;
    double mm = std::strtod(rest.c_str(), &end);
    if (end == rest.c_str()) return std::nullopt;
    double v = dd + mm / 60.0;
    if (hemi == 'W') v = -v;
    return v;
}

std::optional<int> cup_elev(std::string_view s) {
    if (s.empty()) return std::nullopt;
    auto buf = std::string(s);
    char* end = nullptr;
    double v = std::strtod(buf.c_str(), &end);
    if (end == buf.c_str()) return std::nullopt;
    std::string_view unit(end);
    while (!unit.empty() && unit.front() == ' ') unit.remove_prefix(1);
    if (unit.size() >= 2 && (unit[0] == 'f' || unit[0] == 'F') &&
        (unit[1] == 't' || unit[1] == 'T')) {
        v *= 0.3048;
    }
    return static_cast<int>(v + (v >= 0 ? 0.5 : -0.5));
}

std::string fmt_lat(double v) {
    char hemi = (v < 0) ? 'S' : 'N';
    v = std::abs(v);
    int dd = static_cast<int>(v);
    double mm = (v - dd) * 60.0;
    char buf[32];
    std::snprintf(buf, sizeof buf, "%02d%06.3f%c", dd, mm, hemi);
    return buf;
}

std::string fmt_lon(double v) {
    char hemi = (v < 0) ? 'W' : 'E';
    v = std::abs(v);
    int dd = static_cast<int>(v);
    double mm = (v - dd) * 60.0;
    char buf[32];
    std::snprintf(buf, sizeof buf, "%03d%06.3f%c", dd, mm, hemi);
    return buf;
}

std::string quote_if_needed(const std::string& s) {
    if (s.find(',') == std::string::npos && s.find('"') == std::string::npos) return s;
    std::string out = "\"";
    for (char c : s) { if (c == '"') out += '"'; out += c; }
    out += '"';
    return out;
}

}  // namespace

WpFormat detect_format(std::string_view text) {
    auto first = first_nonempty_line(text);
    if (first.empty()) return WpFormat::unknown;

    if (icontains_at_start(first, "<?xml") || icontains_at_start(first, "<gpx"))
        return WpFormat::gpx;

    if (icontains_at_start(first, "name,code")) return WpFormat::cup;
    if (count_commas(first) >= 10)              return WpFormat::cup;
    if (count_commas(first) >= 1)               return WpFormat::csv;
    return WpFormat::unknown;
}

ParseOutcome parse_cup(std::string_view text) {
    if (text.size() >= 3 && text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);

    ParseResult out;
    std::size_t lineno = 0;
    bool header_consumed = false;

    while (!text.empty()) {
        ++lineno;
        auto nl = text.find('\n');
        std::string_view line = (nl == std::string_view::npos) ? text : text.substr(0, nl);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        text.remove_prefix(line.size() + (nl == std::string_view::npos ? 0 : 1));

        if (line.empty()) continue;
        if (line.find("-----Related Tasks-----") != std::string_view::npos) break;

        auto fields = split_csv_line(line);
        if (fields.size() < 5) continue;

        if (!header_consumed) {
            header_consumed = true;
            std::string first = fields[0];
            std::transform(first.begin(), first.end(), first.begin(),
                           [](unsigned char c){ return static_cast<char>(std::tolower(c)); });
            if (first == "name") continue;
        }

        Waypoint w;
        w.name    = fields[0];
        w.code    = fields.size() > 1 ? fields[1] : "";
        w.country = fields.size() > 2 ? fields[2] : "";
        auto la   = cup_lat(fields[3]);
        auto lo   = cup_lon(fields[4]);
        if (!la) return ParseOutcome::failure(ParseError{lineno, "bad lat: " + fields[3]});
        if (!lo) return ParseOutcome::failure(ParseError{lineno, "bad lon: " + fields[4]});
        w.lat_deg = *la;
        w.lon_deg = *lo;

        if (fields.size() > 5 && !fields[5].empty()) {
            auto elev = cup_elev(fields[5]);
            if (elev) w.elev_m = *elev;
            else      out.warnings.push_back("line " + std::to_string(lineno) +
                                             ": missing elevation, defaulted to 0");
        } else {
            out.warnings.push_back("line " + std::to_string(lineno) +
                                   ": missing elevation, defaulted to 0");
        }
        if (fields.size() > 6)  w.style = fields[6];
        if (fields.size() > 10) w.desc  = fields[10];

        out.waypoints.push_back(std::move(w));
    }
    return ParseOutcome::success(std::move(out));
}

ParseOutcome parse_gpx(std::string_view) {
    return ParseOutcome::failure(ParseError{0, "unsupported_format"});
}

ParseOutcome parse_csv(std::string_view) {
    return ParseOutcome::failure(ParseError{0, "unsupported_format"});
}

std::string serialize_cup(const std::vector<Waypoint>& wps) {
    std::string out = "name,code,country,lat,lon,elev,style,rwdir,rwlen,freq,desc\r\n";
    for (const auto& w : wps) {
        out += quote_if_needed(w.name);    out += ',';
        out += quote_if_needed(w.code);    out += ',';
        out += quote_if_needed(w.country); out += ',';
        out += fmt_lat(w.lat_deg);         out += ',';
        out += fmt_lon(w.lon_deg);         out += ',';
        out += std::to_string(w.elev_m);   out += "m,";
        out += w.style.empty() ? std::string("1") : w.style; out += ',';
        out += ",,,";
        out += quote_if_needed(w.desc);
        out += "\r\n";
    }
    return out;
}

}  // namespace telemetry
