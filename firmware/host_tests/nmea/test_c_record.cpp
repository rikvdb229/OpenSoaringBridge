#include "nmea/c_record.hpp"

#include <gtest/gtest.h>

using nmea::parse_c_record;
using nmea::parse_c_task_header;

namespace {

constexpr double kTol = 1e-5;

}  // namespace

TEST(CRecord, ParsesNorthEastCommaSeparator) {
    const auto wp = parse_c_record("C4658600N00651800E,Yverdon");
    ASSERT_TRUE(wp.has_value());
    EXPECT_NEAR(wp->lat, 46.97667, kTol);
    EXPECT_NEAR(wp->lon,  6.86333, kTol);
    EXPECT_EQ(wp->name, "Yverdon");
}

TEST(CRecord, ParsesSouthWestSpaceSeparator) {
    // -33° 56.500' lat, -70° 41.250' lon.
    const auto wp = parse_c_record("C3356500S07041250W Santiago");
    ASSERT_TRUE(wp.has_value());
    EXPECT_NEAR(wp->lat, -33.94167, kTol);
    EXPECT_NEAR(wp->lon, -70.68750, kTol);
    EXPECT_EQ(wp->name, "Santiago");
}

TEST(CRecord, AcceptsLeadingWhitespace) {
    const auto wp = parse_c_record("   C4658600N00651800E,Yverdon");
    ASSERT_TRUE(wp.has_value());
    EXPECT_EQ(wp->name, "Yverdon");
}

TEST(CRecord, StripsTrailingCRLF) {
    const auto wp = parse_c_record("C4658600N00651800E,Yverdon\r\n");
    ASSERT_TRUE(wp.has_value());
    EXPECT_EQ(wp->name, "Yverdon");
}

TEST(CRecord, AllowsEmptyName) {
    const auto wp = parse_c_record("C4658600N00651800E");
    ASSERT_TRUE(wp.has_value());
    EXPECT_EQ(wp->name, "");
}

TEST(CRecord, AllowsEmptyNameAfterSeparator) {
    const auto wp = parse_c_record("C4658600N00651800E,");
    ASSERT_TRUE(wp.has_value());
    EXPECT_EQ(wp->name, "");
}

TEST(CRecord, RejectsMissingCPrefix) {
    EXPECT_FALSE(parse_c_record("4658600N00651800E,Yverdon").has_value());
}

TEST(CRecord, RejectsMissingDirectionLetter) {
    // No N/S between lat digits and lon digits.
    EXPECT_FALSE(parse_c_record("C465860000651800E,Yverdon").has_value());
    // No E/W between lon digits and the name.
    EXPECT_FALSE(parse_c_record("C4658600N00651800,Yverdon").has_value());
}

TEST(CRecord, RejectsNonDigitInCoordinates) {
    EXPECT_FALSE(parse_c_record("C465X600N00651800E,Yverdon").has_value());
    EXPECT_FALSE(parse_c_record("C4658600N00X51800E,Yverdon").has_value());
}

TEST(CRecord, RejectsTooShort) {
    EXPECT_FALSE(parse_c_record("C123").has_value());
    EXPECT_FALSE(parse_c_record("").has_value());
}

TEST(CRecord, RejectsIllegalMinutesValue) {
    // Whole minutes >= 60 is malformed in DDMMmmm.
    EXPECT_FALSE(parse_c_record("C4660000N00651800E,Bad").has_value());
}

TEST(CRecord, AcceptsLowercaseC) {
    // Be tolerant — some IGC writers emit lowercase. Direction letters
    // remain uppercase per spec.
    const auto wp = parse_c_record("c4658600N00651800E,Yverdon");
    ASSERT_TRUE(wp.has_value());
    EXPECT_EQ(wp->name, "Yverdon");
}

TEST(CRecord, RejectsLowercaseDirection) {
    EXPECT_FALSE(parse_c_record("C4658600n00651800E,Yverdon").has_value());
    EXPECT_FALSE(parse_c_record("C4658600N00651800e,Yverdon").has_value());
}

TEST(CTaskHeader, ParsesPowerMouseDefault) {
    // Real wire data captured from PowerMouse 7.40 — first line of the
    // $PFLAC,A,TASK,... reply on a default task.
    const auto hdr = parse_c_task_header("C010170000000000000000100Default task");
    ASSERT_TRUE(hdr.has_value());
    EXPECT_EQ(hdr->description, "Default task");
}

TEST(CTaskHeader, AllowsEmptyDescription) {
    const auto hdr = parse_c_task_header("C000000000000000000000000");
    ASSERT_TRUE(hdr.has_value());
    EXPECT_EQ(hdr->description, "");
}

TEST(CTaskHeader, AcceptsLeadingWhitespace) {
    const auto hdr = parse_c_task_header("   C010170000000000000000100Default task");
    ASSERT_TRUE(hdr.has_value());
    EXPECT_EQ(hdr->description, "Default task");
}

TEST(CTaskHeader, StripsTrailingCRLF) {
    const auto hdr = parse_c_task_header("C010170000000000000000100Default task\r\n");
    ASSERT_TRUE(hdr.has_value());
    EXPECT_EQ(hdr->description, "Default task");
}

TEST(CTaskHeader, RejectsTooShort) {
    EXPECT_FALSE(parse_c_task_header("C0101700000").has_value());
    EXPECT_FALSE(parse_c_task_header("").has_value());
}

TEST(CTaskHeader, RejectsNonDigitInPrefix) {
    // Letter inside the 24-digit prefix → fail (otherwise we'd misread
    // a waypoint C-record like "C4658600N00651800E,..." as a header).
    EXPECT_FALSE(parse_c_task_header("C4658600N00651800E,Yverdon").has_value());
    EXPECT_FALSE(parse_c_task_header("C01017000000000000000010XDefault").has_value());
}

TEST(CTaskHeader, RejectsMissingCPrefix) {
    EXPECT_FALSE(parse_c_task_header("010170000000000000000100Default task").has_value());
}
