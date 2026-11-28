#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "telemetry/waypoint.hpp"  // for ParseError

// Pilot roster data type and JSON parse/serialise. Pure functions, no I/O,
// host-testable. Used by the on-device `pilot_store` component (which holds
// the persistent roster on the shared `userdata` LittleFS partition) and by
// the HTTP handlers in `http_api`.
//
// On-disk and wire format are the same JSON: an array of objects each with
// at least a `name` string field. Unknown extra fields are accepted and
// ignored, leaving room for future additions (e.g. fai_id, license_no)
// without bumping a schema version.

namespace telemetry {

constexpr std::size_t kMaxPilots = 500;

struct Pilot {
    std::string name;
};

inline bool operator==(const Pilot& a, const Pilot& b) { return a.name == b.name; }

class PilotsParseOutcome {
    bool               ok_ = false;
    std::vector<Pilot> value_;
    ParseError         error_;
public:
    static PilotsParseOutcome success(std::vector<Pilot> v) {
        PilotsParseOutcome o; o.ok_ = true;  o.value_ = std::move(v); return o;
    }
    static PilotsParseOutcome failure(ParseError e) {
        PilotsParseOutcome o; o.ok_ = false; o.error_ = std::move(e); return o;
    }

    bool                       has_value() const { return ok_; }
    explicit                   operator bool() const { return ok_; }
    const std::vector<Pilot>&  operator*()  const { return value_; }
    std::vector<Pilot>&        operator*()        { return value_; }
    const std::vector<Pilot>*  operator->() const { return &value_; }
    std::vector<Pilot>*        operator->()       { return &value_; }
    const ParseError&          error()      const { return error_; }
};

// Parse `[{"name":"..."}, ...]`. Enforces:
//   - top-level array of objects
//   - each object has a non-empty `name` string field
//   - no duplicate names (case-sensitive)
//   - array length <= kMaxPilots
// Unknown extra fields per object are accepted and ignored. ParseError.line
// is best-effort (1-based line where the offending byte sits, 0 = "no line").
PilotsParseOutcome parse_pilots_json(std::string_view text);

// Stable, deterministic JSON. Round-trip:
//   parse_pilots_json(serialize_pilots_json(p)).value == p
std::string serialize_pilots_json(const std::vector<Pilot>& pilots);

}  // namespace telemetry
