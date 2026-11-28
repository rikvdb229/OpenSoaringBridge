#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

#include "nmea/line_reader.hpp"

using namespace nmea;

namespace {

void feed(LineReader& r, std::string_view s) {
    const auto* p = reinterpret_cast<const std::uint8_t*>(s.data());
    r.push(std::span<const std::uint8_t>(p, s.size()));
}

std::vector<std::string> drain(LineReader& r) {
    std::vector<std::string> out;
    while (auto line = r.pop_line()) {
        out.push_back(std::move(*line));
    }
    return out;
}

}  // namespace

TEST(LineReader, CompleteSingleLine) {
    LineReader r;
    feed(r, "$PFLAX*43\r\n");
    const auto lines = drain(r);
    ASSERT_EQ(lines.size(), 1U);
    EXPECT_EQ(lines[0], "$PFLAX*43");
}

TEST(LineReader, FragmentedByteByByte) {
    LineReader r;
    const std::string_view s = "$PFLAX*43\r\n";
    for (char c : s) {
        feed(r, std::string_view(&c, 1));
    }
    const auto lines = drain(r);
    ASSERT_EQ(lines.size(), 1U);
    EXPECT_EQ(lines[0], "$PFLAX*43");
}

TEST(LineReader, JunkBeforeDollar) {
    LineReader r;
    feed(r, "garbage garbage$PFLAX*43\r\n");
    const auto lines = drain(r);
    ASSERT_EQ(lines.size(), 1U);
    EXPECT_EQ(lines[0], "$PFLAX*43");
}

TEST(LineReader, MultipleLinesInOnePush) {
    LineReader r;
    feed(r, "$PFLAX*43\r\n$PFLAX*43\n$k*6B\r\n");
    const auto lines = drain(r);
    ASSERT_EQ(lines.size(), 3U);
    EXPECT_EQ(lines[0], "$PFLAX*43");
    EXPECT_EQ(lines[1], "$PFLAX*43");
    EXPECT_EQ(lines[2], "$k*6B");
}

TEST(LineReader, IncompleteLineAtEnd) {
    LineReader r;
    feed(r, "$PFLAX*43\r\n$PART");
    const auto lines = drain(r);
    ASSERT_EQ(lines.size(), 1U);
    // Feeding the rest later completes the second line.
    feed(r, "IAL*");
    // Compute "PARTIAL" XOR checksum:
    // P=50, A=41, R=52, T=54, I=49, A=41, L=4C
    // 50^41=11, 11^52=43, 43^54=17, 17^49=5E, 5E^41=1F, 1F^4C=53
    feed(r, "53\r\n");
    const auto lines2 = drain(r);
    ASSERT_EQ(lines2.size(), 1U);
    EXPECT_EQ(lines2[0], "$PARTIAL*53");
}

TEST(LineReader, BadChecksumDiscarded) {
    LineReader r;
    feed(r, "$PFLAX*99\r\n$PFLAX*43\r\n");
    const auto lines = drain(r);
    ASSERT_EQ(lines.size(), 1U);
    EXPECT_EQ(lines[0], "$PFLAX*43");
    EXPECT_GE(r.dropped_count(), 1U);
}

TEST(LineReader, OverLengthBodyDiscarded) {
    LineReader r(/*max_line_bytes=*/32);
    std::string huge = "$";
    huge.append(100, 'X');
    huge += "*00\r\n";
    feed(r, huge);
    // Followed by a valid line — reader must have recovered.
    feed(r, "$PFLAX*43\r\n");
    const auto lines = drain(r);
    ASSERT_EQ(lines.size(), 1U);
    EXPECT_EQ(lines[0], "$PFLAX*43");
}

TEST(LineReader, DollarInBodyRestarts) {
    LineReader r;
    // "$junk" body, then a new "$PFLAX*43" before the first line closes.
    feed(r, "$junk$PFLAX*43\r\n");
    const auto lines = drain(r);
    ASSERT_EQ(lines.size(), 1U);
    EXPECT_EQ(lines[0], "$PFLAX*43");
}

TEST(LineReader, CRLFInBodyDiscards) {
    LineReader r;
    feed(r, "$NOSTAR\r\n$PFLAX*43\r\n");
    const auto lines = drain(r);
    ASSERT_EQ(lines.size(), 1U);
    EXPECT_EQ(lines[0], "$PFLAX*43");
}

TEST(LineReader, EmptyPushProducesNoLines) {
    LineReader r;
    r.push({});
    EXPECT_FALSE(r.pop_line().has_value());
}

TEST(LineReader, NonHexChecksumDiscards) {
    LineReader r;
    feed(r, "$PFLAX*XY\r\n$PFLAX*43\r\n");
    const auto lines = drain(r);
    ASSERT_EQ(lines.size(), 1U);
    EXPECT_EQ(lines[0], "$PFLAX*43");
}

TEST(LineReader, RealisticPFLAU) {
    // A longer sentence approximating real FLARM output.
    // Body = "PFLAU,3,1,2,1,0,,0,,"
    // Compute XOR:
    // P=50, F=46, L=4C, A=41, U=55, ,=2C, 3=33, ,=2C, 1=31, ,=2C, 2=32, ,=2C, 1=31, ,=2C, 0=30, ,=2C, ,=2C, 0=30, ,=2C, ,=2C
    LineReader r;
    const std::string body = "PFLAU,3,1,2,1,0,,0,,";
    std::uint8_t cs = 0;
    for (char c : body) cs = static_cast<std::uint8_t>(cs ^ static_cast<std::uint8_t>(c));
    char buf[3];
    std::snprintf(buf, sizeof(buf), "%02X", cs);
    const std::string line = "$" + body + "*" + buf + "\r\n";
    feed(r, line);
    const auto lines = drain(r);
    ASSERT_EQ(lines.size(), 1U);
    EXPECT_EQ(lines[0], line.substr(0, line.size() - 2));
}
