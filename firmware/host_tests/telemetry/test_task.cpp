#include "telemetry/task.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

using telemetry::Task;
using telemetry::parse_tasks_json;
using telemetry::parse_task_object;
using telemetry::serialize_tasks_json;
using telemetry::serialize_task_object;
using telemetry::kMaxTasks;
using telemetry::kMaxWaypointsPerTask;

namespace {

Task make(const char* name, std::initializer_list<const char*> wps) {
    Task t;
    t.name = name;
    for (const char* w : wps) t.waypoints.emplace_back(w);
    return t;
}

}  // namespace

// ─── parse: happy path ─────────────────────────────────────────────────

TEST(TaskJson, ParsesEmptyArray) {
    auto r = parse_tasks_json("[]");
    ASSERT_TRUE(r.has_value()) << r.error().reason;
    EXPECT_TRUE(r->empty());
}

TEST(TaskJson, ParsesSingleTask) {
    auto r = parse_tasks_json(R"([{"name":"Triangle 250","waypoints":["KILA","VIVA","DALG","KILA"]}])");
    ASSERT_TRUE(r.has_value()) << r.error().reason;
    ASSERT_EQ(r->size(), 1u);
    EXPECT_EQ((*r)[0].name, "Triangle 250");
    ASSERT_EQ((*r)[0].waypoints.size(), 4u);
    EXPECT_EQ((*r)[0].waypoints[0], "KILA");
    EXPECT_EQ((*r)[0].waypoints[3], "KILA");
}

TEST(TaskJson, IgnoresUnknownFields) {
    // Forward-compat: a future "track" / "distance_km" field must not break parsing.
    const auto src = R"([{"name":"T","waypoints":["A","B"],"track_deg":42,"distance_km":210}])";
    auto r = parse_tasks_json(src);
    ASSERT_TRUE(r.has_value()) << r.error().reason;
    EXPECT_EQ((*r)[0].name, "T");
    EXPECT_EQ((*r)[0].waypoints.size(), 2u);
}

TEST(TaskJson, RoundTrip) {
    const std::vector<Task> in = {
        make("Local Triangle", {"KILA","VIVA","DALG","KILA"}),
        make("FAI 300",        {"KILA","ALPS","SUNS","KILA"}),
    };
    const auto json = serialize_tasks_json(in);
    auto r = parse_tasks_json(json);
    ASSERT_TRUE(r.has_value()) << r.error().reason;
    EXPECT_EQ(*r, in);
}

TEST(TaskJson, RoundTripWithLastUsedUs) {
    Task in;
    in.name = "Local Triangle";
    in.waypoints = {"KILA","VIVA","DALG","KILA"};
    in.last_used_us = 1746268800000000LL;  // 2025-05-03T08:00:00Z, microseconds
    const auto json = serialize_tasks_json({in});
    auto r = parse_tasks_json(json);
    ASSERT_TRUE(r.has_value()) << r.error().reason;
    ASSERT_EQ(r->size(), 1u);
    EXPECT_EQ((*r)[0].name, in.name);
    EXPECT_EQ((*r)[0].waypoints, in.waypoints);
    EXPECT_EQ((*r)[0].last_used_us, in.last_used_us);
}

TEST(TaskJson, ParsesV1FileWithoutLastUsedUs) {
    // v1 entries (shipped before the field existed) round-trip with 0.
    // Critical for users who don't tap the picker before reboot — their
    // existing tasks.json must keep working.
    auto r = parse_tasks_json(R"([{"name":"Old","waypoints":["A","B","C"]}])");
    ASSERT_TRUE(r.has_value()) << r.error().reason;
    ASSERT_EQ(r->size(), 1u);
    EXPECT_EQ((*r)[0].name, "Old");
    EXPECT_EQ((*r)[0].last_used_us, 0);
}

TEST(TaskJson, IgnoresMalformedLastUsedUs) {
    // Hand-edited file with a stringified number — ignored gracefully.
    auto r = parse_tasks_json(
        R"([{"name":"X","waypoints":["A","B"],"last_used_us":"not_a_number"}])");
    ASSERT_TRUE(r.has_value()) << r.error().reason;
    ASSERT_EQ(r->size(), 1u);
    EXPECT_EQ((*r)[0].last_used_us, 0);
}

TEST(TaskJson, SerializeOmitsZeroLastUsedUs) {
    // v1-shaped JSON for never-used tasks keeps the disk format minimal.
    const auto json = serialize_tasks_json({make("X", {"A","B"})});
    EXPECT_EQ(json, R"([{"name":"X","waypoints":["A","B"]}])");
}

TEST(TaskJson, ToleratesWhitespace) {
    auto r = parse_tasks_json(
        "  [\n  { \"name\" : \"T\" , \"waypoints\" : [ \"A\" , \"B\" ] }\n]\n");
    ASSERT_TRUE(r.has_value()) << r.error().reason;
    EXPECT_EQ((*r)[0].name, "T");
}

// ─── parse: schema errors ──────────────────────────────────────────────

TEST(TaskJson, RejectsTopLevelObject) {
    auto r = parse_tasks_json(R"({"name":"X","waypoints":["A","B"]})");
    EXPECT_FALSE(r.has_value());
    EXPECT_EQ(r.error().reason, "expected_array");
}

TEST(TaskJson, RejectsMissingName) {
    auto r = parse_tasks_json(R"([{"waypoints":["A","B"]}])");
    EXPECT_FALSE(r.has_value());
    EXPECT_EQ(r.error().reason, "missing_name");
}

TEST(TaskJson, RejectsEmptyName) {
    auto r = parse_tasks_json(R"([{"name":"","waypoints":["A","B"]}])");
    EXPECT_FALSE(r.has_value());
    EXPECT_EQ(r.error().reason, "empty_name");
}

TEST(TaskJson, RejectsMissingWaypoints) {
    auto r = parse_tasks_json(R"([{"name":"X"}])");
    EXPECT_FALSE(r.has_value());
    EXPECT_EQ(r.error().reason, "missing_waypoints");
}

TEST(TaskJson, RejectsSingleWaypoint) {
    auto r = parse_tasks_json(R"([{"name":"X","waypoints":["A"]}])");
    EXPECT_FALSE(r.has_value());
    EXPECT_EQ(r.error().reason, "empty_waypoints");
}

TEST(TaskJson, RejectsEmptyWaypointName) {
    auto r = parse_tasks_json(R"([{"name":"X","waypoints":["A",""]}])");
    EXPECT_FALSE(r.has_value());
    EXPECT_EQ(r.error().reason, "empty_waypoint");
}

TEST(TaskJson, RejectsDuplicateName) {
    auto r = parse_tasks_json(
        R"([{"name":"T","waypoints":["A","B"]},{"name":"T","waypoints":["C","D"]}])");
    EXPECT_FALSE(r.has_value());
    EXPECT_EQ(r.error().reason, "duplicate_name");
}

TEST(TaskJson, RejectsTooManyWaypoints) {
    std::string src = R"([{"name":"T","waypoints":[)";
    for (std::size_t i = 0; i <= kMaxWaypointsPerTask; ++i) {
        if (i) src += ',';
        src += '"';
        src += "WP";
        src += std::to_string(i);
        src += '"';
    }
    src += "]}]";
    auto r = parse_tasks_json(src);
    EXPECT_FALSE(r.has_value());
    EXPECT_EQ(r.error().reason, "too_many_waypoints");
}

TEST(TaskJson, RejectsTooManyTasks) {
    std::string src = "[";
    for (std::size_t i = 0; i <= kMaxTasks; ++i) {
        if (i) src += ',';
        src += R"({"name":"T)";
        src += std::to_string(i);
        src += R"(","waypoints":["A","B"]})";
    }
    src += "]";
    auto r = parse_tasks_json(src);
    EXPECT_FALSE(r.has_value());
    EXPECT_EQ(r.error().reason, "too_many");
}

// ─── single-task object (recent-task NVS slot) ─────────────────────────

TEST(TaskJson, RoundTripObject) {
    const Task in = make("Quick Hop", {"A","B","C"});
    const auto json = serialize_task_object(in);
    Task out;
    ASSERT_TRUE(parse_task_object(json, out));
    EXPECT_EQ(out, in);
}

TEST(TaskJson, ParseObjectRejectsArray) {
    Task out;
    EXPECT_FALSE(parse_task_object("[]", out));
}

TEST(TaskJson, ParseObjectRejectsEmpty) {
    Task out;
    EXPECT_FALSE(parse_task_object("", out));
}

TEST(TaskJson, ParseObjectIgnoresExtraFields) {
    Task out;
    ASSERT_TRUE(parse_task_object(R"({"name":"X","waypoints":["A","B"],"flown_at":"2026-04-26"})", out));
    EXPECT_EQ(out.name, "X");
    EXPECT_EQ(out.waypoints.size(), 2u);
}
