# Waypoint Library Implementation Plan (Phase 6b)

> **For Claude:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement this plan task-by-task.

**Goal:** Persistent on-device waypoint library (≤1000 entries), populated by importing CUP files from a PC upload or an SD-card file, with Replace semantics. Survives reboot, works without an SD card.

**Architecture:** New 512 KB `wplib` LittleFS partition on internal flash holds `library.cup` (CUP text verbatim, atomic rewrite). New `wp_store` component is the storage façade. Pure parsers (`parse_cup`, `serialize_cup`, `detect_format`) live in `telemetry` so they are host-testable. SD card is a transport medium, not the source of truth. HTTP API at `/api/waypoints` and `/api/sd/waypoints` replaces the stubs at [server.cpp:1020-1040](../../firmware/components/http_api/src/server.cpp#L1020-L1040). UI rebuilt with two clearly distinct import sources, auto format detection, preview-before-commit.

**Tech Stack:** ESP-IDF v6.0, ESP32-S3, `joltwallet/littlefs` (managed component), GoogleTest for host tests, vanilla JS for the captive-portal UI.

**Reference docs:** [design](2026-04-25-waypoint-library-design.md). Reference CUP parser logic is the existing JS at [index.html:2773-2802](../../firmware/components/http_api/assets/index.html#L2773-L2802).

---

## Phase A — Pure parsers in `telemetry` (host-testable, no hardware)

Build the CUP parser, serializer, and format sniffer first so everything downstream can rely on them and be tested without flashing a board.

### Task A1: Add `Waypoint` struct + format enum to telemetry

**Files:**
- Create: `firmware/components/telemetry/include/telemetry/waypoint.hpp`
- Modify: `firmware/components/telemetry/CMakeLists.txt` (add new src to both ESP and host branches)
- Create: `firmware/components/telemetry/src/waypoint.cpp` (empty stub for now)

**Step 1: Create the header**

```cpp
// firmware/components/telemetry/include/telemetry/waypoint.hpp
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace telemetry {

struct Waypoint {
    std::string name;        // CUP "name" column, required
    std::string code;        // CUP "code" column, optional
    std::string country;     // 2-letter ISO, optional
    double      lat_deg = 0; // signed decimal degrees
    double      lon_deg = 0; // signed decimal degrees
    int         elev_m  = 0; // metres, 0 when unknown
    std::string style;       // CUP style number as text ("1".."17")
    std::string desc;        // free-form trailing description
};

enum class WpFormat { cup, gpx, csv, unknown };

// Sniffs the first non-empty, non-BOM line.
// CUP: line starts with "name,code" (case-insensitive) or first data row has
// the canonical 11-column layout. GPX: line starts with "<?xml" or "<gpx".
// CSV: comma-separated but no CUP header — delegated to parse_csv to validate.
WpFormat detect_format(std::string_view text);

struct ParseError {
    std::size_t line = 0;       // 1-based, 0 = "no specific line"
    std::string reason;
};

// Parse a CUP file. Returns the parsed list and a vector of non-fatal
// warnings (e.g. defaulted elevations). Returns ParseError on fatal issues
// (header missing, malformed lat/lon).
struct ParseResult {
    std::vector<Waypoint> waypoints;
    std::vector<std::string> warnings;
};

std::expected<ParseResult, ParseError> parse_cup(std::string_view text);

// Phase 6c: real implementations. v1 returns ParseError{"unsupported_format"}.
std::expected<ParseResult, ParseError> parse_gpx(std::string_view text);
std::expected<ParseResult, ParseError> parse_csv(std::string_view text);

// Render a Waypoint list as a CUP file (header + rows + trailing newline).
// Round-trips parse_cup output: parse_cup(serialize_cup(wps)).waypoints == wps
// modulo whitespace normalisation.
std::string serialize_cup(const std::vector<Waypoint>& wps);

}  // namespace telemetry
```

**Step 2: Update CMakeLists.txt**

Modify [firmware/components/telemetry/CMakeLists.txt](../../firmware/components/telemetry/CMakeLists.txt) — add `src/waypoint.cpp` to both branches:

```cmake
if(ESP_PLATFORM)
    idf_component_register(
        SRCS src/parsers.cpp src/live_state.cpp src/nav.cpp src/waypoint.cpp
        INCLUDE_DIRS include
    )
    target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
else()
    add_library(telemetry STATIC src/parsers.cpp src/live_state.cpp src/nav.cpp src/waypoint.cpp)
    target_include_directories(telemetry PUBLIC include)
    target_compile_features(telemetry PUBLIC cxx_std_20)
endif()
```

**Step 3: Empty stub in `src/waypoint.cpp`**

```cpp
#include "telemetry/waypoint.hpp"
namespace telemetry {
// Implementations land in A2–A5.
}
```

**Step 4: Confirm the host build still links**

Run from `firmware/host_tests/build`:
```
cmake --build . --target telemetry
```
Expected: clean build.

**Step 5: Commit**

```
git add firmware/components/telemetry/
git commit -m "Add Waypoint struct + parser API to telemetry"
```

---

### Task A2: `detect_format` + tests

**Files:**
- Modify: `firmware/components/telemetry/src/waypoint.cpp`
- Create: `firmware/host_tests/telemetry/test_waypoint.cpp`
- Modify: `firmware/host_tests/telemetry/CMakeLists.txt` (add `test_waypoint.cpp`)

**Step 1: Write failing tests first**

```cpp
// firmware/host_tests/telemetry/test_waypoint.cpp
#include <gtest/gtest.h>
#include "telemetry/waypoint.hpp"

using namespace telemetry;

TEST(DetectFormat, CupHeader) {
    EXPECT_EQ(detect_format("name,code,country,lat,lon,elev,style,rwdir,rwlen,freq,desc\n"
                            "Vinon,VIN,FR,4345.40N,00548.53E,425m,2,,,,\n"),
              WpFormat::cup);
}

TEST(DetectFormat, CupNoHeaderButShape) {
    // Some exporters skip the header. First data row is 11 comma-separated
    // fields with embedded NMEA-style lat/lon.
    EXPECT_EQ(detect_format("Vinon,VIN,FR,4345.40N,00548.53E,425m,2,,,,\n"),
              WpFormat::cup);
}

TEST(DetectFormat, Gpx) {
    EXPECT_EQ(detect_format("<?xml version=\"1.0\"?>\n<gpx><wpt lat=\"43\" lon=\"5\"/></gpx>"),
              WpFormat::gpx);
    EXPECT_EQ(detect_format("<gpx><wpt lat=\"43\" lon=\"5\"/></gpx>"),
              WpFormat::gpx);
}

TEST(DetectFormat, Empty) {
    EXPECT_EQ(detect_format(""),                  WpFormat::unknown);
    EXPECT_EQ(detect_format("   \n  \n"),         WpFormat::unknown);
}

TEST(DetectFormat, BomStripped) {
    // UTF-8 BOM in front of a CUP header should still detect as CUP.
    EXPECT_EQ(detect_format("\xEF\xBB\xBFname,code,country,lat,lon,elev,style,rwdir,rwlen,freq,desc\n"),
              WpFormat::cup);
}
```

**Step 2: Run, verify failure**

```
cmake --build firmware/host_tests/build --target test_telemetry
ctest --test-dir firmware/host_tests/build -R DetectFormat -V
```
Expected: link error (undefined `detect_format`) or test failures.

**Step 3: Implement in `src/waypoint.cpp`**

```cpp
#include "telemetry/waypoint.hpp"
#include <algorithm>
#include <cctype>

namespace telemetry {

namespace {
std::string_view first_nonempty_line(std::string_view text) {
    // Strip UTF-8 BOM if present.
    if (text.size() >= 3 && text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
    while (!text.empty()) {
        auto nl = text.find('\n');
        std::string_view line = (nl == std::string_view::npos) ? text : text.substr(0, nl);
        // Trim trailing CR and leading whitespace.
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
}  // namespace

WpFormat detect_format(std::string_view text) {
    auto first = first_nonempty_line(text);
    if (first.empty()) return WpFormat::unknown;

    // GPX
    if (icontains_at_start(first, "<?xml") || icontains_at_start(first, "<gpx"))
        return WpFormat::gpx;

    // CUP — header row OR a data row with the canonical 11+ comma layout.
    if (icontains_at_start(first, "name,code")) return WpFormat::cup;
    if (count_commas(first) >= 10) return WpFormat::cup;

    // Generic CSV — has commas but no CUP signature.
    if (count_commas(first) >= 1) return WpFormat::csv;

    return WpFormat::unknown;
}

// parse_cup, parse_gpx, parse_csv, serialize_cup land in A3–A5.

}  // namespace telemetry
```

**Step 4: Run, verify all DetectFormat tests pass**

```
ctest --test-dir firmware/host_tests/build -R DetectFormat -V
```

**Step 5: Commit**

```
git add firmware/components/telemetry/src/waypoint.cpp \
        firmware/host_tests/telemetry/test_waypoint.cpp \
        firmware/host_tests/telemetry/CMakeLists.txt
git commit -m "Implement detect_format for CUP/GPX/CSV"
```

---

### Task A3: `parse_cup` + tests

**Files:**
- Modify: `firmware/components/telemetry/src/waypoint.cpp`
- Modify: `firmware/host_tests/telemetry/test_waypoint.cpp`

**Step 1: Write failing tests**

```cpp
TEST(ParseCup, MinimalRow) {
    // CUP lat/lon: ddmm.mmmN/S, dddmm.mmmE/W
    auto r = parse_cup("name,code,country,lat,lon,elev,style,rwdir,rwlen,freq,desc\n"
                       "Vinon,VIN,FR,4345.400N,00548.530E,425.0m,2,,,,Demo airfield\n");
    ASSERT_TRUE(r.has_value()) << r.error().reason;
    ASSERT_EQ(r->waypoints.size(), 1u);
    const auto& w = r->waypoints[0];
    EXPECT_EQ(w.name, "Vinon");
    EXPECT_EQ(w.code, "VIN");
    EXPECT_EQ(w.country, "FR");
    EXPECT_NEAR(w.lat_deg, 43.756667, 1e-4);
    EXPECT_NEAR(w.lon_deg,  5.808833, 1e-4);
    EXPECT_EQ(w.elev_m, 425);
    EXPECT_EQ(w.style, "2");
    EXPECT_EQ(w.desc, "Demo airfield");
}

TEST(ParseCup, MultipleRowsAndQuotedNames) {
    auto r = parse_cup(
        "name,code,country,lat,lon,elev,style,rwdir,rwlen,freq,desc\n"
        "\"St-Auban\",STA,FR,4403.430N,00600.500E,460m,2,,,,\n"
        "Sisteron,SIS,FR,4417.350N,00556.770E,500m,5,,,,\n");
    ASSERT_TRUE(r.has_value());
    ASSERT_EQ(r->waypoints.size(), 2u);
    EXPECT_EQ(r->waypoints[0].name, "St-Auban");
    EXPECT_EQ(r->waypoints[1].name, "Sisteron");
}

TEST(ParseCup, NoHeaderStillParses) {
    auto r = parse_cup("Vinon,VIN,FR,4345.400N,00548.530E,425m,2,,,,\n");
    ASSERT_TRUE(r.has_value());
    ASSERT_EQ(r->waypoints.size(), 1u);
}

TEST(ParseCup, MalformedLatRejected) {
    auto r = parse_cup("name,code,country,lat,lon,elev,style,rwdir,rwlen,freq,desc\n"
                       "Bad,B,FR,nope,00500.000E,0m,1,,,,\n");
    ASSERT_FALSE(r.has_value());
    EXPECT_EQ(r.error().line, 2u);
    EXPECT_NE(r.error().reason.find("lat"), std::string::npos);
}

TEST(ParseCup, MissingElevationWarns) {
    auto r = parse_cup("name,code,country,lat,lon,elev,style,rwdir,rwlen,freq,desc\n"
                       "X,X,FR,4345.400N,00548.530E,,1,,,,\n");
    ASSERT_TRUE(r.has_value());
    ASSERT_EQ(r->waypoints.size(), 1u);
    EXPECT_EQ(r->waypoints[0].elev_m, 0);
    ASSERT_EQ(r->warnings.size(), 1u);
}

TEST(ParseCup, TaskBlockIgnored) {
    // SeeYou writes a "-----Related Tasks-----" marker after waypoints.
    auto r = parse_cup(
        "name,code,country,lat,lon,elev,style,rwdir,rwlen,freq,desc\n"
        "Vinon,VIN,FR,4345.400N,00548.530E,425m,2,,,,\n"
        "-----Related Tasks-----\n"
        "\"Task1\",\"Vinon\",\"Vinon\"\n");
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r->waypoints.size(), 1u);
}
```

**Step 2: Run, verify failures**

```
ctest --test-dir firmware/host_tests/build -R ParseCup -V
```

**Step 3: Implement parse_cup**

The reference implementation in [index.html:2773-2802](../../firmware/components/http_api/assets/index.html#L2773-L2802) is the working JS we're porting. Key parsing rules:

- Lines split on `\n`, trailing `\r` stripped.
- Empty lines and the marker `-----Related Tasks-----` (and everything after it) are skipped.
- Each line is split on `,` honouring `"..."`-quoted fields (quotes stripped from output).
- Header row detected by lowercasing the first cell and matching `name`. Header is consumed, not emitted.
- Lat: `ddmm.mmm[NS]` → degrees + minutes/60, sign by N/S.
- Lon: `dddmm.mmm[EW]` → degrees + minutes/60, sign by E/W.
- Elevation: trailing `m` or `ft` allowed; `ft` × 0.3048; missing = 0 + warning.

```cpp
namespace {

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
    if (auto [p, ec] = std::from_chars(s.data(), s.data() + 2, dd); ec != std::errc{}) return std::nullopt;
    double mm = 0;
    auto rest = s.substr(2);
    auto buf = std::string(rest);  // strtod needs NUL-term
    char* end = nullptr;
    mm = std::strtod(buf.c_str(), &end);
    if (end == buf.c_str()) return std::nullopt;
    double v = dd + mm / 60.0;
    if (hemi == 'S') v = -v;
    return v;
}

std::optional<double> cup_lon(std::string_view s) {
    if (s.size() < 7) return std::nullopt;
    char hemi = static_cast<char>(std::toupper(static_cast<unsigned char>(s.back())));
    if (hemi != 'E' && hemi != 'W') return std::nullopt;
    s.remove_suffix(1);
    int dd = 0;
    if (auto [p, ec] = std::from_chars(s.data(), s.data() + 3, dd); ec != std::errc{}) return std::nullopt;
    auto rest = s.substr(3);
    char* end = nullptr;
    auto buf = std::string(rest);
    double mm = std::strtod(buf.c_str(), &end);
    if (end == buf.c_str()) return std::nullopt;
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
    if (unit == "ft") v *= 0.3048;
    return static_cast<int>(v + (v >= 0 ? 0.5 : -0.5));
}

}  // namespace

std::expected<ParseResult, ParseError> parse_cup(std::string_view text) {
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
        if (fields.size() < 5) continue;  // not a usable row

        if (!header_consumed) {
            header_consumed = true;
            std::string first = fields[0];
            std::transform(first.begin(), first.end(), first.begin(),
                           [](unsigned char c){ return static_cast<char>(std::tolower(c)); });
            if (first == "name") continue;  // header: skip
        }

        Waypoint w;
        w.name    = fields.size() > 0 ? fields[0] : "";
        w.code    = fields.size() > 1 ? fields[1] : "";
        w.country = fields.size() > 2 ? fields[2] : "";
        auto la   = fields.size() > 3 ? cup_lat(fields[3]) : std::nullopt;
        auto lo   = fields.size() > 4 ? cup_lon(fields[4]) : std::nullopt;
        if (!la) return std::unexpected(ParseError{lineno, "bad lat: " + (fields.size() > 3 ? fields[3] : "")});
        if (!lo) return std::unexpected(ParseError{lineno, "bad lon: " + (fields.size() > 4 ? fields[4] : "")});
        w.lat_deg = *la;
        w.lon_deg = *lo;

        if (fields.size() > 5) {
            auto elev = cup_elev(fields[5]);
            if (elev) w.elev_m = *elev;
            else      out.warnings.push_back("line " + std::to_string(lineno) + ": missing elevation, defaulted to 0");
        } else {
            out.warnings.push_back("line " + std::to_string(lineno) + ": missing elevation, defaulted to 0");
        }
        if (fields.size() > 6)  w.style = fields[6];
        if (fields.size() > 10) w.desc  = fields[10];

        out.waypoints.push_back(std::move(w));
    }
    return out;
}
```

Add `#include <charconv>` and `#include <cstdlib>` and `#include <expected>` and `#include <optional>` to the .cpp.

**Step 4: Run, verify all ParseCup tests pass**

```
ctest --test-dir firmware/host_tests/build -R ParseCup -V
```

**Step 5: Commit**

```
git add firmware/components/telemetry/src/waypoint.cpp \
        firmware/host_tests/telemetry/test_waypoint.cpp
git commit -m "Implement parse_cup with lat/lon, elevation, header detection"
```

---

### Task A4: `serialize_cup` + round-trip test

**Files:**
- Modify: `firmware/components/telemetry/src/waypoint.cpp`
- Modify: `firmware/host_tests/telemetry/test_waypoint.cpp`

**Step 1: Write failing round-trip test**

```cpp
TEST(SerializeCup, RoundTrip) {
    Waypoint w{ .name="Vinon", .code="VIN", .country="FR",
                .lat_deg=43.756667, .lon_deg=5.808833,
                .elev_m=425, .style="2", .desc="Demo" };
    auto text = serialize_cup({w});
    auto r = parse_cup(text);
    ASSERT_TRUE(r.has_value());
    ASSERT_EQ(r->waypoints.size(), 1u);
    const auto& w2 = r->waypoints[0];
    EXPECT_EQ(w2.name, w.name);
    EXPECT_NEAR(w2.lat_deg, w.lat_deg, 1e-4);
    EXPECT_NEAR(w2.lon_deg, w.lon_deg, 1e-4);
    EXPECT_EQ(w2.elev_m, w.elev_m);
    EXPECT_EQ(w2.desc, w.desc);
}

TEST(SerializeCup, EmptyHasHeader) {
    auto text = serialize_cup({});
    EXPECT_NE(text.find("name,code,country"), std::string::npos);
}
```

**Step 2: Run, verify failure**

**Step 3: Implement `serialize_cup`**

```cpp
namespace {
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

std::string serialize_cup(const std::vector<Waypoint>& wps) {
    std::string out = "name,code,country,lat,lon,elev,style,rwdir,rwlen,freq,desc\r\n";
    for (const auto& w : wps) {
        out += quote_if_needed(w.name);    out += ',';
        out += quote_if_needed(w.code);    out += ',';
        out += quote_if_needed(w.country); out += ',';
        out += fmt_lat(w.lat_deg);         out += ',';
        out += fmt_lon(w.lon_deg);         out += ',';
        out += std::to_string(w.elev_m);   out += "m,";
        out += w.style.empty() ? "1" : w.style; out += ',';
        out += ",,,";
        out += quote_if_needed(w.desc);
        out += "\r\n";
    }
    return out;
}
```

**Step 4: Run all parse/serialize tests**

```
ctest --test-dir firmware/host_tests/build -R "ParseCup|SerializeCup|DetectFormat" -V
```

**Step 5: Commit**

```
git add firmware/components/telemetry/src/waypoint.cpp \
        firmware/host_tests/telemetry/test_waypoint.cpp
git commit -m "Implement serialize_cup with round-trip test"
```

---

### Task A5: Stub GPX/CSV with `unsupported_format`

**Files:**
- Modify: `firmware/components/telemetry/src/waypoint.cpp`

```cpp
std::expected<ParseResult, ParseError> parse_gpx(std::string_view) {
    return std::unexpected(ParseError{0, "unsupported_format"});
}
std::expected<ParseResult, ParseError> parse_csv(std::string_view) {
    return std::unexpected(ParseError{0, "unsupported_format"});
}
```

**Commit:**
```
git add firmware/components/telemetry/src/waypoint.cpp
git commit -m "Stub parse_gpx/parse_csv until Phase 6c"
```

---

## Phase B — Storage layer (`wp_store` component)

### Task B1: Add `wplib` partition row

**Files:**
- Modify: `firmware/partitions.csv`

**Step 1: Edit `partitions.csv`**

```
# Name,    Type, SubType, Offset,   Size
nvs,       data, nvs,     0x9000,   0x6000
otadata,   data, ota,     0xF000,   0x2000
phy_init,  data, phy,     0x11000,  0x1000
ota_0,     app,  ota_0,   0x20000,  0x400000
ota_1,     app,  ota_1,   0x420000, 0x400000
wplib,     data, littlefs, 0x820000, 0x80000
# Remaining 7.5 MB of the 16 MB flash is unpartitioned; reserved for a future
# data partition (e.g. onboard FATFS for IGC archive when SD is absent).
```

**Step 2: Verify offsets**

```
0x820000 + 0x80000 = 0x8A0000  (well within 0x1000000 = 16 MB)
0x820000 % 0x1000 = 0           (4 KB aligned for data partitions ✓)
```

**Step 3: Build firmware to confirm partition table accepts the new row**

In a PowerShell session:
```
. 'C:\Espressif\tools\Microsoft.v6.0.PowerShell_profile.ps1'
cd D:\CodeProjects\ClassicFlarmBridge\firmware
idf.py build
```
Expected: build succeeds; partition warning (if any) is informational.

**Step 4: Commit**

```
git add firmware/partitions.csv
git commit -m "Reserve 512 KB wplib littlefs partition"
```

---

### Task B2: Add `joltwallet/littlefs` managed component dep

**Files:**
- Create: `firmware/components/wp_store/idf_component.yml`

```yaml
dependencies:
  joltwallet/littlefs: "^1.14.0"
```

**Step 1: Create the file** (only after `wp_store` directory exists from B3 — reorder if needed; or create the directory now and put a placeholder CMakeLists.txt).

For now, just create the directory and yml; `idf.py build` will fetch the component into `managed_components/`.

**Step 2: Build to fetch**

```
idf.py reconfigure
```

**Step 3: Confirm fetch**

```
ls firmware/managed_components/
```
Expected: `joltwallet__littlefs` directory present.

**Step 4: Commit**

```
git add firmware/components/wp_store/idf_component.yml \
        firmware/dependencies.lock
git commit -m "Pull in joltwallet/littlefs for wp_store"
```

---

### Task B3: `wp_store` component skeleton

**Files:**
- Create: `firmware/components/wp_store/CMakeLists.txt`
- Create: `firmware/components/wp_store/include/wp_store/wp_store.hpp`
- Create: `firmware/components/wp_store/src/wp_store.cpp`

**Step 1: CMakeLists**

```cmake
idf_component_register(
    SRCS src/wp_store.cpp
    INCLUDE_DIRS include
    REQUIRES
        telemetry
        sd_store
        log
        vfs
)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_20)
```

(`joltwallet/littlefs` is pulled implicitly via the managed component idf_component.yml.)

**Step 2: Header**

```cpp
// firmware/components/wp_store/include/wp_store/wp_store.hpp
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "telemetry/waypoint.hpp"

namespace wp_store {

struct Status {
    bool          mounted        = false;
    std::uint64_t partition_size = 0;
    std::uint64_t used_bytes     = 0;
    std::size_t   waypoint_count = 0;
};

// One-time mount of the wplib partition. Formats on first boot if blank.
// Logs and returns silently on failure — list() will then return empty and
// replace_all() will return false. Called from app_main.
void init();

Status status();

// Snapshot of the current library, in declaration order.
std::vector<telemetry::Waypoint> list();

// Replace the library atomically. Returns false on validation failure
// (count > 1000) or write failure. The live library is unchanged on failure.
bool replace_all(std::span<const telemetry::Waypoint> wps);

bool add(const telemetry::Waypoint& wp);            // appends, returns false on overflow
bool remove_by_name(const std::string& name);

// Write the current library as `library.cup` to /sdcard/waypoints/.
// Returns false when SD is absent / write fails. Mirrors archive_mirror_enabled().
bool export_to_sd();

// Hard limit, kept here so wire layer can return 413 before parsing succeeds.
constexpr std::size_t kMaxWaypoints = 1000;

}  // namespace wp_store
```

**Step 3: Empty stub `src/wp_store.cpp`**

```cpp
#include "wp_store/wp_store.hpp"
namespace wp_store {
void init() {}
Status status() { return {}; }
std::vector<telemetry::Waypoint> list() { return {}; }
bool replace_all(std::span<const telemetry::Waypoint>) { return false; }
bool add(const telemetry::Waypoint&) { return false; }
bool remove_by_name(const std::string&) { return false; }
bool export_to_sd() { return false; }
}
```

**Step 4: Add `wp_store` to main's REQUIRES**

Modify [firmware/main/CMakeLists.txt](../../firmware/main/CMakeLists.txt) — add `wp_store` between `sd_store` and `captive_portal`.

**Step 5: Build**

```
idf.py build
```
Expected: clean build.

**Step 6: Commit**

```
git add firmware/components/wp_store/ firmware/main/CMakeLists.txt
git commit -m "Scaffold wp_store component with stub API"
```

---

### Task B4: Mount LittleFS on boot

**Files:**
- Modify: `firmware/components/wp_store/src/wp_store.cpp`

**Step 1: Implement `init()` and `status()`**

```cpp
#include "wp_store/wp_store.hpp"
#include "esp_littlefs.h"
#include "esp_log.h"

namespace wp_store {

namespace {
constexpr const char* TAG       = "wp_store";
constexpr const char* kBasePath = "/wplib";
constexpr const char* kPartLabel = "wplib";
bool g_mounted = false;
}

void init() {
    esp_vfs_littlefs_conf_t conf = {
        .base_path              = kBasePath,
        .partition_label        = kPartLabel,
        .format_if_mount_failed = true,
        .dont_mount             = false,
    };
    esp_err_t err = esp_vfs_littlefs_register(&conf);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "littlefs mount failed: %s", esp_err_to_name(err));
        return;
    }
    g_mounted = true;
    ESP_LOGI(TAG, "wplib mounted at %s", kBasePath);
}

Status status() {
    Status s;
    s.mounted = g_mounted;
    if (g_mounted) {
        std::size_t total = 0, used = 0;
        if (esp_littlefs_info(kPartLabel, &total, &used) == ESP_OK) {
            s.partition_size = total;
            s.used_bytes     = used;
        }
        s.waypoint_count = list().size();
    }
    return s;
}

}  // namespace wp_store
```

**Step 2: Wire into app_main**

Modify [firmware/main/app_main.cpp](../../firmware/main/app_main.cpp) — add include and init call near `sd_store::init();` at line 209:

```cpp
#include "wp_store/wp_store.hpp"
// ...
sd_store::init();
wp_store::init();
```

**Step 3: Flash + boot, confirm log line**

```
idf.py -p COM<port> flash monitor
```
Expected log: `I (xxxx) wp_store: wplib mounted at /wplib`.

**Step 4: Commit**

```
git add firmware/components/wp_store/src/wp_store.cpp \
        firmware/main/app_main.cpp
git commit -m "Mount wplib littlefs on boot"
```

---

### Task B5: Implement `list()` reading `library.cup`

**Files:**
- Modify: `firmware/components/wp_store/src/wp_store.cpp`

**Step 1: Implement**

```cpp
#include "telemetry/waypoint.hpp"
#include <cstdio>
#include <sys/stat.h>

std::vector<telemetry::Waypoint> list() {
    if (!g_mounted) return {};
    const std::string path = std::string(kBasePath) + "/library.cup";
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return {};
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0) { std::fclose(f); return {}; }
    std::string text(static_cast<std::size_t>(st.st_size), '\0');
    std::size_t got = std::fread(text.data(), 1, text.size(), f);
    std::fclose(f);
    text.resize(got);
    auto r = telemetry::parse_cup(text);
    if (!r.has_value()) {
        ESP_LOGW(TAG, "library.cup parse error line %zu: %s",
                 r.error().line, r.error().reason.c_str());
        return {};
    }
    return std::move(r->waypoints);
}
```

**Step 2: Smoke test on device**

Add a one-shot log line in `init()` after mount:
```cpp
ESP_LOGI(TAG, "library has %zu waypoints", list().size());
```
On a fresh partition this prints `0`. (Remove the line in the next task or leave as INFO.)

**Step 3: Commit**

```
git commit -am "Implement wp_store::list reading library.cup via parse_cup"
```

---

### Task B6: Implement `replace_all()` with atomic rename

**Files:**
- Modify: `firmware/components/wp_store/src/wp_store.cpp`

**Step 1: Implement**

```cpp
bool replace_all(std::span<const telemetry::Waypoint> wps) {
    if (!g_mounted) return false;
    if (wps.size() > kMaxWaypoints) return false;

    const std::string final_path = std::string(kBasePath) + "/library.cup";
    const std::string tmp_path   = final_path + ".tmp";

    std::vector<telemetry::Waypoint> copy(wps.begin(), wps.end());
    std::string text = telemetry::serialize_cup(copy);

    FILE* f = std::fopen(tmp_path.c_str(), "wb");
    if (!f) { ESP_LOGE(TAG, "open .tmp failed"); return false; }
    std::size_t want = text.size();
    std::size_t got  = std::fwrite(text.data(), 1, want, f);
    int sync = std::fflush(f);
    int close = std::fclose(f);
    if (got != want || sync != 0 || close != 0) {
        ESP_LOGE(TAG, "write .tmp failed (got=%zu want=%zu sync=%d)", got, want, sync);
        std::remove(tmp_path.c_str());
        return false;
    }
    if (std::rename(tmp_path.c_str(), final_path.c_str()) != 0) {
        ESP_LOGE(TAG, "rename .tmp -> library.cup failed");
        std::remove(tmp_path.c_str());
        return false;
    }
    ESP_LOGI(TAG, "library replaced (%zu waypoints, %zu bytes)", wps.size(), text.size());
    return true;
}

bool add(const telemetry::Waypoint& wp) {
    auto cur = list();
    if (cur.size() >= kMaxWaypoints) return false;
    cur.push_back(wp);
    return replace_all(cur);
}

bool remove_by_name(const std::string& name) {
    auto cur = list();
    auto it = std::remove_if(cur.begin(), cur.end(),
                             [&](const telemetry::Waypoint& w){ return w.name == name; });
    if (it == cur.end()) return false;
    cur.erase(it, cur.end());
    return replace_all(cur);
}

bool export_to_sd() {
    if (!sd_store::archive_mirror_enabled() && !sd_store::status().mounted) return false;
    auto wps = list();
    auto text = telemetry::serialize_cup(wps);
    std::vector<std::uint8_t> bytes(text.begin(), text.end());
    return sd_store::write_waypoints_library(bytes);  // helper added in C6
}
```

**Step 2: Build (will fail until C6 adds `sd_store::write_waypoints_library`)**

That's expected — leave this task half-done until after C6. Or temporarily stub `export_to_sd()` to `return false;` for now and revisit in Phase C. Choose:

- **Recommended:** stub now, real impl in C6.
- Reason: keeps the commit graph honest (no unbuildable intermediate states).

**Step 3: Build, verify clean**

```
idf.py build
```

**Step 4: Manual on-device test**

Boot the device, then from a host:
```
curl -sX PUT http://192.168.4.1/api/waypoints \
  -H 'Content-Type: application/json' \
  -d '[]'
```
This still hits the existing stub — wp_store isn't wired into HTTP yet (Phase C). For a direct check, drop a one-shot test in `init()` after mount that calls `replace_all` with one synthetic waypoint and logs `list().size()`. Remove the test code after verifying.

**Step 5: Commit**

```
git commit -am "Implement wp_store atomic replace_all + add/remove"
```

---

## Phase C — HTTP wire-up

### Task C1: Replace `GET /api/waypoints` with real list

**Files:**
- Modify: `firmware/components/http_api/src/server.cpp` (the handler at line 1021)
- Modify: `firmware/components/http_api/CMakeLists.txt` — add `wp_store` to REQUIRES

**Step 1: Add `wp_store` REQUIRES**

Open [firmware/components/http_api/CMakeLists.txt](../../firmware/components/http_api/CMakeLists.txt) and add `wp_store` to the REQUIRES list.

**Step 2: Replace `waypoints_handler` GET branch**

```cpp
esp_err_t HttpApi::waypoints_handler(httpd_req_t* req) {
    if (req->method == HTTP_GET) {
        auto wps = wp_store::list();
        cJSON* root = cJSON_CreateArray();
        for (const auto& w : wps) {
            cJSON* o = cJSON_CreateObject();
            cJSON_AddStringToObject(o, "name", w.name.c_str());
            cJSON_AddStringToObject(o, "code", w.code.c_str());
            cJSON_AddNumberToObject(o, "lat",  w.lat_deg);
            cJSON_AddNumberToObject(o, "lon",  w.lon_deg);
            cJSON_AddNumberToObject(o, "elev", w.elev_m);
            cJSON_AddStringToObject(o, "style", w.style.c_str());
            cJSON_AddStringToObject(o, "desc",  w.desc.c_str());
            cJSON_AddItemToArray(root, o);
        }
        char* json = cJSON_PrintUnformatted(root);
        httpd_resp_set_type(req, CT_JSON);
        esp_err_t e = httpd_resp_sendstr(req, json);
        cJSON_free(json);
        cJSON_Delete(root);
        return e;
    }
    // PUT branch in Task C2
    return send_json_error(req, "405 Method Not Allowed", "GET or PUT");
}
```

Add `#include "wp_store/wp_store.hpp"` near the top of `server.cpp`.

**Step 3: Build, flash, smoke test**

```
curl -s http://192.168.4.1/api/waypoints
```
Expected: `[]` on a fresh partition.

**Step 4: Commit**

```
git commit -am "Wire GET /api/waypoints to wp_store::list"
```

---

### Task C2: `PUT /api/waypoints` — replace whole library from JSON

**Files:**
- Modify: `firmware/components/http_api/src/server.cpp`

**Step 1: Implement PUT branch**

```cpp
if (req->method == HTTP_PUT) {
    const auto body = read_body(req);
    cJSON* root = cJSON_Parse(body.c_str());
    if (!cJSON_IsArray(root)) {
        cJSON_Delete(root);
        return send_json_error(req, "400 Bad Request", "expected JSON array");
    }
    int n = cJSON_GetArraySize(root);
    if (static_cast<std::size_t>(n) > wp_store::kMaxWaypoints) {
        cJSON_Delete(root);
        return send_json_error(req, "413 Payload Too Large", "too many waypoints");
    }
    std::vector<telemetry::Waypoint> wps;
    wps.reserve(static_cast<std::size_t>(n));
    cJSON* item;
    cJSON_ArrayForEach(item, root) {
        telemetry::Waypoint w;
        cJSON* j;
        if ((j = cJSON_GetObjectItem(item, "name")) && cJSON_IsString(j)) w.name = j->valuestring;
        if ((j = cJSON_GetObjectItem(item, "code")) && cJSON_IsString(j)) w.code = j->valuestring;
        if ((j = cJSON_GetObjectItem(item, "lat"))  && cJSON_IsNumber(j)) w.lat_deg = j->valuedouble;
        if ((j = cJSON_GetObjectItem(item, "lon"))  && cJSON_IsNumber(j)) w.lon_deg = j->valuedouble;
        if ((j = cJSON_GetObjectItem(item, "elev")) && cJSON_IsNumber(j)) w.elev_m  = j->valueint;
        if ((j = cJSON_GetObjectItem(item, "style")) && cJSON_IsString(j)) w.style = j->valuestring;
        if ((j = cJSON_GetObjectItem(item, "desc")) && cJSON_IsString(j)) w.desc  = j->valuestring;
        if (w.name.empty()) {
            cJSON_Delete(root);
            return send_json_error(req, "400 Bad Request", "waypoint missing name");
        }
        wps.push_back(std::move(w));
    }
    cJSON_Delete(root);
    if (!wp_store::replace_all(wps)) {
        return send_json_error(req, "507 Insufficient Storage", "replace_all failed");
    }
    return send_json_ok(req);
}
```

**Step 2: Smoke test**

```
curl -sX PUT http://192.168.4.1/api/waypoints \
  -H 'Content-Type: application/json' \
  -d '[{"name":"Vinon","lat":43.7567,"lon":5.8089,"elev":425}]'
curl -s http://192.168.4.1/api/waypoints
```
Expected: PUT returns `{"ok":true}`; GET returns the waypoint. Reboot, GET again — still there.

**Step 3: Commit**

```
git commit -am "Wire PUT /api/waypoints to wp_store::replace_all"
```

---

### Task C3: `POST /api/waypoints/preview` — parse without commit

**Files:**
- Modify: `firmware/components/http_api/src/server.cpp` (replace the existing `waypoints_import_handler` at line 1035)
- Modify: `firmware/components/http_api/include/http_api/server.hpp` (rename / split handlers if needed)

**Step 1: Replace the handler with preview**

```cpp
esp_err_t HttpApi::waypoints_preview_handler(httpd_req_t* req) {
    const auto body = read_body(req);
    auto fmt = telemetry::detect_format(body);
    if (fmt == telemetry::WpFormat::unknown) {
        return send_json_error(req, "400 Bad Request", "unknown format");
    }
    std::expected<telemetry::ParseResult, telemetry::ParseError> r =
        (fmt == telemetry::WpFormat::cup) ? telemetry::parse_cup(body) :
        (fmt == telemetry::WpFormat::gpx) ? telemetry::parse_gpx(body) :
                                            telemetry::parse_csv(body);
    if (!r.has_value()) {
        cJSON* err = cJSON_CreateObject();
        cJSON_AddStringToObject(err, "error", "parse_failed");
        cJSON_AddNumberToObject(err, "line",  static_cast<double>(r.error().line));
        cJSON_AddStringToObject(err, "reason", r.error().reason.c_str());
        char* j = cJSON_PrintUnformatted(err);
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_set_type(req, CT_JSON);
        esp_err_t e = httpd_resp_sendstr(req, j);
        cJSON_free(j);
        cJSON_Delete(err);
        return e;
    }
    if (r->waypoints.size() > wp_store::kMaxWaypoints) {
        return send_json_error(req, "413 Payload Too Large", "too many waypoints");
    }
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "format",
        fmt == telemetry::WpFormat::cup ? "cup" :
        fmt == telemetry::WpFormat::gpx ? "gpx" : "csv");
    cJSON_AddNumberToObject(root, "count", static_cast<double>(r->waypoints.size()));
    cJSON* sample = cJSON_AddArrayToObject(root, "sample");
    for (std::size_t i = 0; i < std::min<std::size_t>(10, r->waypoints.size()); ++i) {
        cJSON* o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "name", r->waypoints[i].name.c_str());
        cJSON_AddNumberToObject(o, "lat",  r->waypoints[i].lat_deg);
        cJSON_AddNumberToObject(o, "lon",  r->waypoints[i].lon_deg);
        cJSON_AddItemToArray(sample, o);
    }
    cJSON* warns = cJSON_AddArrayToObject(root, "warnings");
    for (const auto& w : r->warnings) cJSON_AddItemToArray(warns, cJSON_CreateString(w.c_str()));
    char* j = cJSON_PrintUnformatted(root);
    httpd_resp_set_type(req, CT_JSON);
    esp_err_t e = httpd_resp_sendstr(req, j);
    cJSON_free(j);
    cJSON_Delete(root);
    return e;
}
```

**Step 2: Register the route**

In the route table at [server.cpp:1932](../../firmware/components/http_api/src/server.cpp#L1932), replace `/api/waypoints/import` with `/api/waypoints/preview` (`waypoints_preview_handler`). Import gets re-added in C4.

**Step 3: Smoke test**

```
curl -sX POST http://192.168.4.1/api/waypoints/preview \
     -H 'Content-Type: text/plain' \
     --data-binary @example.cup
```
Expected: JSON with `count`, `sample`, `warnings`.

**Step 4: Commit**

```
git commit -am "Add POST /api/waypoints/preview"
```

---

### Task C4: `POST /api/waypoints/import` — parse + commit

**Files:**
- Modify: `firmware/components/http_api/src/server.cpp`
- Modify: `firmware/components/http_api/include/http_api/server.hpp`

**Step 1: Add `waypoints_import_handler` (parse via same path as preview, then commit)**

Factor a static helper that returns either the parsed list or writes the error response, and use it from both handlers. Then `waypoints_import_handler` calls `wp_store::replace_all` and returns `{ok:true, count:N}`.

**Step 2: Register route at line 1932**

```cpp
{ .uri = "/api/waypoints/preview", .method = HTTP_POST, .handler = waypoints_preview_handler, .user_ctx = this },
{ .uri = "/api/waypoints/import",  .method = HTTP_POST, .handler = waypoints_import_handler,  .user_ctx = this },
```

**Step 3: End-to-end smoke**

```
curl -sX POST http://192.168.4.1/api/waypoints/import \
     -H 'Content-Type: text/plain' \
     --data-binary @example.cup
curl -s http://192.168.4.1/api/waypoints | head -c 200
```

**Step 4: Power-loss test**

While a large import is in flight, pull power. Reboot. `GET /api/waypoints` must return the *previous* library or empty — never a half-written file.

**Step 5: Commit**

```
git commit -am "Add POST /api/waypoints/import (parse + atomic commit)"
```

---

### Task C5: `GET /api/waypoints/export` — download library as `.cup`

**Files:**
- Modify: `firmware/components/http_api/src/server.cpp`

**Step 1: Implement**

```cpp
esp_err_t HttpApi::waypoints_export_handler(httpd_req_t* req) {
    auto wps = wp_store::list();
    auto text = telemetry::serialize_cup(wps);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"library.cup\"");
    return httpd_resp_send(req, text.data(), text.size());
}
```

**Step 2: Register**

```cpp
{ .uri = "/api/waypoints/export", .method = HTTP_GET, .handler = waypoints_export_handler, .user_ctx = this },
```

**Step 3: Test**

```
curl -s http://192.168.4.1/api/waypoints/export | head -3
```

**Step 4: Commit**

```
git commit -am "Add GET /api/waypoints/export"
```

---

### Task C6: `sd_store::list_dir` + `write_waypoints_library`

**Files:**
- Modify: `firmware/components/sd_store/include/sd_store/sd_store.hpp`
- Modify: `firmware/components/sd_store/src/sd_store.cpp`

**Step 1: Add helpers** (header)

```cpp
// Lists files in /sdcard/<subdir>/ whose extension is in `exts` (lowercased,
// includes leading dot, e.g. ".cup"). Empty when no SD or empty directory.
std::vector<std::string> list_dir(const std::string& subdir,
                                  std::span<const std::string> exts);

// Read a file from /sdcard/waypoints/<filename>. Returns false on missing.
bool read_waypoints_file(const std::string& filename, std::string& out);

// Write the library to /sdcard/waypoints/library.cup. Returns false when
// SD absent or write fails.
bool write_waypoints_library(std::span<const std::uint8_t> bytes);
```

**Step 2: Implement** (mirrors `list_igc`, `read_igc`, `append_igc`).

**Step 3: Wire `wp_store::export_to_sd` to call `sd_store::write_waypoints_library`** (replace the stub from Task B6).

**Step 4: Commit**

```
git commit -am "Add sd_store::list_dir + read/write helpers for waypoints/"
```

---

### Task C7: `GET /api/sd/waypoints`

**Files:**
- Modify: `firmware/components/http_api/src/server.cpp`

**Step 1: Handler**

```cpp
esp_err_t HttpApi::sd_waypoints_handler(httpd_req_t* req) {
    if (!sd_store::status().mounted) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        return send_json_error(req, "503", "sd_not_present");
    }
    static const std::string exts[] = {".cup", ".gpx", ".csv"};
    auto files = sd_store::list_dir("waypoints", std::span<const std::string>(exts));
    cJSON* root = cJSON_CreateArray();
    for (const auto& f : files) cJSON_AddItemToArray(root, cJSON_CreateString(f.c_str()));
    char* j = cJSON_PrintUnformatted(root);
    httpd_resp_set_type(req, CT_JSON);
    esp_err_t e = httpd_resp_sendstr(req, j);
    cJSON_free(j);
    cJSON_Delete(root);
    return e;
}
```

**Step 2: Register and smoke test with a card containing `/waypoints/foo.cup`**

```
curl -s http://192.168.4.1/api/sd/waypoints
```
Expected: `["foo.cup"]`.

**Step 3: Commit**

```
git commit -am "Add GET /api/sd/waypoints listing"
```

---

### Task C8: `?sd=<file>` flag for preview/import

**Step 1:** In `waypoints_preview_handler` and `waypoints_import_handler`, check for the `sd` query parameter. If present, load the file via `sd_store::read_waypoints_file(name, body)` instead of `read_body(req)`. Reuse the same parse/commit path.

**Step 2:** Smoke test:

```
curl -sX POST 'http://192.168.4.1/api/waypoints/preview?sd=foo.cup'
curl -sX POST 'http://192.168.4.1/api/waypoints/import?sd=foo.cup'
```

**Step 3:** Commit.

---

### Task C9: `POST /api/waypoints/export?sd=1`

**Step 1:** Extend `waypoints_export_handler`: when `sd=1` query param is set, call `wp_store::export_to_sd()` and return `{ok:true, path:"/sdcard/waypoints/library.cup"}` instead of streaming the body.

**Step 2:** Smoke test, commit.

---

## Phase D — UI rebuild

### Task D1: Replace `view-waypoints` markup

**Files:**
- Modify: `firmware/components/http_api/assets/index.html`

**Step 1:** Replace the `view-waypoints` section (around [index.html:1396-1430](../../firmware/components/http_api/assets/index.html#L1396)) with the layout in [the design doc](2026-04-25-waypoint-library-design.md#ui):
- Radio toggle between "From file" and "From SD card", not parallel inputs.
- Drop the format dropdown.
- Drop the paste textarea.
- Move `[Save library] [Export to PC] [→ SD]` into the Library card footer.

**Step 2:** Reload the page from the device, eyeball the layout, commit.

---

### Task D2: Wire JS for the radio toggle + auto format detection

**Step 1:** When "From file" is picked, the file input is enabled and the SD picker is greyed. When "From SD" is picked, fetch `/api/sd/waypoints`, populate the dropdown, grey on `503`.

**Step 2:** "Preview" button:
- File mode: `FileReader.readAsText` → `POST /api/waypoints/preview` with the body.
- SD mode: `POST /api/waypoints/preview?sd=<file>` with no body.
- Display result in a modal: format, count, first 10 names, warnings, `[Cancel] [Replace library]`.

**Step 3:** "Replace library" → same body to `/api/waypoints/import`. On success, refresh the library list.

**Step 4:** Commit.

---

### Task D3: Wire library Save / Export-to-PC / Export-to-SD buttons

**Step 1:**
- `[Save library]`: `PUT /api/waypoints` with the in-RAM array.
- `[Export to PC]`: `window.location = '/api/waypoints/export'`.
- `[→ SD]`: `POST /api/waypoints/export?sd=1`. Disable the button when SD not mounted.

**Step 2:** Commit.

---

### Task D4: Update mock API for dev-without-device

**Files:**
- Modify: `firmware/components/http_api/assets/index.html` (the mock API at line 1885)

**Step 1:** Replace the `/api/waypoints/import` mock with the new `/preview` and `/import` endpoints. Add a mock `/api/sd/waypoints` returning `[]`. Make the mock import actually replace `MOCK_STATE.waypoints` so the UI behaves the same locally.

**Step 2:** Commit.

---

## Phase E — Verification gate

Final end-to-end test before closing the phase:

1. Boot the device with no SD inserted.
2. From the captive portal, upload your example `.cup`. Click Preview, then Replace.
3. Reboot. Confirm library survives (GET `/api/waypoints` returns the same set).
4. Insert an SD card with a fresh FAT32 filesystem.
5. Click `[→ SD]`. Confirm `/sdcard/waypoints/library.cup` appears.
6. Pull the card, read it on the laptop, byte-compare with the original CUP file (modulo CRLF normalisation).
7. Re-insert the card; click "From SD" → pick the file → Preview → Replace. Library reloads identically.
8. Kill power mid-import: confirm the previous library is intact (no half-written file).

If all 8 pass, mark Phase 6b complete. Update project_firmware_phase_state_2026-04-21.md (a private working note) memory note with the new state.

---

## Out of scope for this plan

Deferred to Phase 6c (separate plan):
- Real `parse_gpx` + `parse_csv`.
- Merge-on-import (option B from the brainstorm).
- Paste-textarea import.
- In-place row editing of lat/lon (current `+ Add` covers correction).
- Bulk delete UI.
