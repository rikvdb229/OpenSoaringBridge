#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "telemetry/waypoint.hpp"  // ParseError

// Task library data type and JSON parse/serialise. Pure functions, no I/O,
// host-testable. Used by the on-device `task_store` component (persistent on
// the shared `userdata` LittleFS partition) and by the HTTP handlers.
//
// On-disk and wire format are the same JSON: an array of objects each with
// a non-empty `name` string and a `waypoints` array of waypoint-name strings
// (resolved at use time against the live wp_store). Unknown extra fields are
// accepted and ignored, leaving room for future additions (start sector,
// observation zones, scoring metadata) without bumping a schema version.

namespace telemetry {

constexpr std::size_t kMaxTasks            = 100;
constexpr std::size_t kMaxWaypointsPerTask = 32;

struct Task {
    std::string              name;          // unique within the library, non-empty
    std::vector<std::string> waypoints;     // referenced by name; size in [2, kMaxWaypointsPerTask]
    // Last time this task was loaded into the Declare view, in microseconds
    // since the Unix epoch (client clock; the bridge has no RTC). Used by
    // the picker to sort recents-first. Optional in JSON for back-compat
    // with v1 entries — parsing a v1 file yields 0 here.
    std::int64_t             last_used_us = 0;
};

inline bool operator==(const Task& a, const Task& b) {
    return a.name == b.name && a.waypoints == b.waypoints && a.last_used_us == b.last_used_us;
}

class TasksParseOutcome {
    bool              ok_ = false;
    std::vector<Task> value_;
    ParseError        error_;
public:
    static TasksParseOutcome success(std::vector<Task> v) {
        TasksParseOutcome o; o.ok_ = true;  o.value_ = std::move(v); return o;
    }
    static TasksParseOutcome failure(ParseError e) {
        TasksParseOutcome o; o.ok_ = false; o.error_ = std::move(e); return o;
    }

    bool                       has_value() const { return ok_; }
    explicit                   operator bool() const { return ok_; }
    const std::vector<Task>&   operator*()  const { return value_; }
    std::vector<Task>&         operator*()        { return value_; }
    const std::vector<Task>*   operator->() const { return &value_; }
    std::vector<Task>*         operator->()       { return &value_; }
    const ParseError&          error()      const { return error_; }
};

// Parse `[{"name":"...","waypoints":["WP1","WP2",...]}, ...]`. Enforces:
//   - top-level array of objects
//   - each object has a non-empty `name` and a `waypoints` array
//   - `waypoints` length in [2, kMaxWaypointsPerTask]; each entry non-empty
//   - no duplicate task names (case-sensitive)
//   - array length <= kMaxTasks
// Unknown extra fields per object are accepted and ignored.
TasksParseOutcome parse_tasks_json(std::string_view text);

// Stable, deterministic JSON. Round-trip:
//   parse_tasks_json(serialize_tasks_json(t)).value == t
std::string serialize_tasks_json(const std::vector<Task>& tasks);

// Convenience: serialise a single task as a flat JSON object — used by the
// recent-task NVS slot (one task only, not an array).
std::string serialize_task_object(const Task& task);

// Parse a single object (NOT wrapped in an array). For the recent-task slot.
// Returns false on failure; same validation as parse_tasks_json per-element.
bool parse_task_object(std::string_view text, Task& out);

}  // namespace telemetry
