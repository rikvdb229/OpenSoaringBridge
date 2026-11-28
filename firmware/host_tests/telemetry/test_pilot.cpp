#include "telemetry/pilot.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

using telemetry::Pilot;
using telemetry::parse_pilots_json;
using telemetry::serialize_pilots_json;
using telemetry::kMaxPilots;

namespace {

std::vector<Pilot> make(std::initializer_list<const char*> names) {
    std::vector<Pilot> v;
    for (const char* n : names) v.push_back({n});
    return v;
}

}  // namespace

// ─── parse: happy path ──────────────────────────────────────────────────

TEST(PilotJson, ParsesEmptyArray) {
    auto r = parse_pilots_json("[]");
    ASSERT_TRUE(r.has_value()) << r.error().reason;
    EXPECT_TRUE(r->empty());
}

TEST(PilotJson, ParsesSinglePilot) {
    auto r = parse_pilots_json(R"([{"name":"Alice Smith"}])");
    ASSERT_TRUE(r.has_value()) << r.error().reason;
    ASSERT_EQ(r->size(), 1u);
    EXPECT_EQ((*r)[0].name, "Alice Smith");
}

TEST(PilotJson, ParsesMultiplePilots) {
    auto r = parse_pilots_json(R"([{"name":"Alice"},{"name":"Bob"},{"name":"Charlie"}])");
    ASSERT_TRUE(r.has_value()) << r.error().reason;
    ASSERT_EQ(r->size(), 3u);
    EXPECT_EQ((*r)[0].name, "Alice");
    EXPECT_EQ((*r)[1].name, "Bob");
    EXPECT_EQ((*r)[2].name, "Charlie");
}

TEST(PilotJson, ToleratesWhitespace) {
    auto r = parse_pilots_json("  [\n  { \"name\" : \"Alice\" } ,\n  { \"name\" : \"Bob\" }\n]\n");
    ASSERT_TRUE(r.has_value()) << r.error().reason;
    ASSERT_EQ(r->size(), 2u);
    EXPECT_EQ((*r)[0].name, "Alice");
    EXPECT_EQ((*r)[1].name, "Bob");
}

TEST(PilotJson, IgnoresUnknownFields) {
    auto r = parse_pilots_json(R"([{"name":"Alice","fai_id":"D-1234","notes":"club founder"}])");
    ASSERT_TRUE(r.has_value()) << r.error().reason;
    ASSERT_EQ(r->size(), 1u);
    EXPECT_EQ((*r)[0].name, "Alice");
}

TEST(PilotJson, ToleratesUtf8Names) {
    // François with proper UTF-8 c-cedilla. Bytes are passed through verbatim.
    const std::string text = R"([{"name":"François"},{"name":"Hervé"}])";
    auto r = parse_pilots_json(text);
    ASSERT_TRUE(r.has_value()) << r.error().reason;
    ASSERT_EQ(r->size(), 2u);
    EXPECT_EQ((*r)[0].name, "Fran\xc3\xa7ois");
    EXPECT_EQ((*r)[1].name, "Hervé");
}

TEST(PilotJson, ParsesEscapedQuoteAndBackslash) {
    auto r = parse_pilots_json(R"([{"name":"O\"Brien"},{"name":"path\\to"}])");
    ASSERT_TRUE(r.has_value()) << r.error().reason;
    ASSERT_EQ(r->size(), 2u);
    EXPECT_EQ((*r)[0].name, "O\"Brien");
    EXPECT_EQ((*r)[1].name, "path\\to");
}

// ─── parse: schema errors ───────────────────────────────────────────────

TEST(PilotJson, RejectsTopLevelObject) {
    auto r = parse_pilots_json(R"({"name":"Alice"})");
    EXPECT_FALSE(r.has_value());
    EXPECT_EQ(r.error().reason, "expected_array");
}

TEST(PilotJson, RejectsArrayOfStrings) {
    auto r = parse_pilots_json(R"(["Alice","Bob"])");
    EXPECT_FALSE(r.has_value());
    EXPECT_EQ(r.error().reason, "expected_object");
}

TEST(PilotJson, RejectsMissingNameKey) {
    auto r = parse_pilots_json(R"([{"foo":"bar"}])");
    EXPECT_FALSE(r.has_value());
    EXPECT_EQ(r.error().reason, "missing_name");
}

TEST(PilotJson, RejectsEmptyName) {
    auto r = parse_pilots_json(R"([{"name":""}])");
    EXPECT_FALSE(r.has_value());
    EXPECT_EQ(r.error().reason, "empty_name");
}

TEST(PilotJson, RejectsNonStringName) {
    auto r = parse_pilots_json(R"([{"name":42}])");
    EXPECT_FALSE(r.has_value());
    EXPECT_EQ(r.error().reason, "missing_name");
}

TEST(PilotJson, RejectsDuplicateNames) {
    auto r = parse_pilots_json(R"([{"name":"Alice"},{"name":"Alice"}])");
    EXPECT_FALSE(r.has_value());
    EXPECT_EQ(r.error().reason, "duplicate_name");
}

TEST(PilotJson, RejectsOversize) {
    std::string text = "[";
    for (std::size_t i = 0; i < kMaxPilots + 1; ++i) {
        if (i > 0) text += ',';
        text += "{\"name\":\"P" + std::to_string(i) + "\"}";
    }
    text += "]";
    auto r = parse_pilots_json(text);
    EXPECT_FALSE(r.has_value());
    EXPECT_EQ(r.error().reason, "too_many");
}

TEST(PilotJson, AllowsExactlyMaxSize) {
    std::string text = "[";
    for (std::size_t i = 0; i < kMaxPilots; ++i) {
        if (i > 0) text += ',';
        text += "{\"name\":\"P" + std::to_string(i) + "\"}";
    }
    text += "]";
    auto r = parse_pilots_json(text);
    ASSERT_TRUE(r.has_value()) << r.error().reason;
    EXPECT_EQ(r->size(), kMaxPilots);
}

TEST(PilotJson, RejectsMalformedJson) {
    // Unquoted key — any specific parse error is fine, just must reject.
    auto r = parse_pilots_json("[{name:Alice}]");
    EXPECT_FALSE(r.has_value());
}

TEST(PilotJson, RejectsTrailingGarbage) {
    auto r = parse_pilots_json(R"([{"name":"Alice"}]xyz)");
    EXPECT_FALSE(r.has_value());
}

TEST(PilotJson, RejectsEmptyInput) {
    auto r = parse_pilots_json("");
    EXPECT_FALSE(r.has_value());
}

TEST(PilotJson, RejectsUnterminatedString) {
    auto r = parse_pilots_json(R"([{"name":"Alice)");
    EXPECT_FALSE(r.has_value());
}

// ─── serialize ──────────────────────────────────────────────────────────

TEST(PilotJson, SerializesEmpty) {
    EXPECT_EQ(serialize_pilots_json({}), "[]");
}

TEST(PilotJson, SerializesSingle) {
    EXPECT_EQ(serialize_pilots_json(make({"Alice"})), R"([{"name":"Alice"}])");
}

TEST(PilotJson, SerializesEscapesQuoteAndBackslash) {
    EXPECT_EQ(serialize_pilots_json(make({"O\"Brien"})),
              R"([{"name":"O\"Brien"}])");
    EXPECT_EQ(serialize_pilots_json(make({"path\\to"})),
              R"([{"name":"path\\to"}])");
}

TEST(PilotJson, RoundTripPreservesNames) {
    auto original = make({"Alice", "Bob Jones", "François", "O\"Brien", "back\\slash"});
    auto text = serialize_pilots_json(original);
    auto parsed = parse_pilots_json(text);
    ASSERT_TRUE(parsed.has_value()) << parsed.error().reason;
    EXPECT_EQ(*parsed, original);
}
