#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Waypoint library data types and format-detection / parsing / serialisation
// API. Pure functions, no I/O, host-testable. Used by the on-device
// `wp_store` component (which holds the persistent library on a LittleFS
// partition) and by the HTTP handlers in `http_api`.
//
// Format priority: CUP is fully supported in v1; GPX/CSV parsers are stubbed
// and return ParseError{"unsupported_format"} until Phase 6c. detect_format
// still recognises them so users get a precise error.

namespace telemetry {

struct Waypoint {
    std::string name;        // CUP "name" column, required
    std::string code;        // CUP "code" column, optional
    std::string country;     // 2-letter ISO, optional
    double      lat_deg = 0; // signed decimal degrees
    double      lon_deg = 0; // signed decimal degrees
    int         elev_m  = 0; // metres, 0 when unknown
    std::string style;       // CUP style as text ("1".."17")
    std::string desc;        // free-form trailing description
};

enum class WpFormat { cup, gpx, csv, unknown };

WpFormat detect_format(std::string_view text);

struct ParseError {
    std::size_t line = 0;       // 1-based; 0 = "no specific line"
    std::string reason;
};

struct ParseResult {
    std::vector<Waypoint>    waypoints;
    std::vector<std::string> warnings;
};

// Sum-type for parse outcomes. C++20-compatible substitute for
// std::expected<ParseResult, ParseError>. Use has_value() / operator-> /
// operator* on success; error() returns the ParseError on failure.
class ParseOutcome {
    bool        ok_ = false;
    ParseResult value_;
    ParseError  error_;
public:
    static ParseOutcome success(ParseResult v) { ParseOutcome o; o.ok_ = true;  o.value_ = std::move(v); return o; }
    static ParseOutcome failure(ParseError e)  { ParseOutcome o; o.ok_ = false; o.error_ = std::move(e); return o; }

    bool                  has_value() const { return ok_; }
    explicit              operator bool() const { return ok_; }
    const ParseResult*    operator->() const { return &value_; }
    ParseResult*          operator->()       { return &value_; }
    const ParseResult&    operator*()  const { return value_; }
    ParseResult&          operator*()        { return value_; }
    const ParseError&     error()      const { return error_; }
};

ParseOutcome parse_cup(std::string_view text);
ParseOutcome parse_gpx(std::string_view text);
ParseOutcome parse_csv(std::string_view text);

// Round-trip stable: parse_cup(serialize_cup(wps)).waypoints == wps modulo
// whitespace normalisation.
std::string serialize_cup(const std::vector<Waypoint>& wps);

}  // namespace telemetry
