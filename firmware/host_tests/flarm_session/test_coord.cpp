#include <gtest/gtest.h>

#include <cmath>

#include "flarm_session/coord.hpp"

using namespace flarm_session;

TEST(Coord, LatSpecFixtureKortrijk) {
    // 50.8410 N  ->  50 deg 50.460 min  ->  "5050460N"
    EXPECT_EQ(lat_deg_to_flarm(50.8410), "5050460N");
}

TEST(Coord, LonSpecFixtureKortrijk) {
    // 3.2710 E  ->  3 deg 16.260 min  ->  "00316260E"
    EXPECT_EQ(lon_deg_to_flarm(3.2710), "00316260E");
}

TEST(Coord, LatSouthernHemisphere) {
    EXPECT_EQ(lat_deg_to_flarm(-33.9500), "3357000S");  // 33 deg 57.000 min S
}

TEST(Coord, LonWesternHemisphere) {
    EXPECT_EQ(lon_deg_to_flarm(-118.4080), "11824480W");  // 118 deg 24.480 min W
}

TEST(Coord, LatZero) {
    EXPECT_EQ(lat_deg_to_flarm(0.0), "0000000N");
}

TEST(Coord, LonZero) {
    EXPECT_EQ(lon_deg_to_flarm(0.0), "00000000E");
}

TEST(Coord, LatOutOfRange) {
    EXPECT_EQ(lat_deg_to_flarm(90.5), "");
    EXPECT_EQ(lat_deg_to_flarm(-91.0), "");
}

TEST(Coord, LonOutOfRange) {
    EXPECT_EQ(lon_deg_to_flarm(181.0), "");
    EXPECT_EQ(lon_deg_to_flarm(-180.5), "");
}

TEST(Coord, RoundTripPositive) {
    const double v = 51.20067;
    const auto s = lat_deg_to_flarm(v);
    const auto back = flarm_to_lat_deg(s);
    ASSERT_TRUE(back.has_value());
    EXPECT_NEAR(*back, v, 1e-5) << " encoded as " << s;
}

TEST(Coord, RoundTripNegativeLat) {
    const double v = -45.7833;
    const auto s = lat_deg_to_flarm(v);
    const auto back = flarm_to_lat_deg(s);
    ASSERT_TRUE(back.has_value());
    EXPECT_NEAR(*back, v, 1e-5);
}

TEST(Coord, RoundTripNegativeLon) {
    const double v = -74.0060;
    const auto s = lon_deg_to_flarm(v);
    const auto back = flarm_to_lon_deg(s);
    ASSERT_TRUE(back.has_value());
    EXPECT_NEAR(*back, v, 1e-5);
}

TEST(Coord, ParseRejectsBadLength) {
    EXPECT_FALSE(flarm_to_lat_deg("5050460").has_value());
    EXPECT_FALSE(flarm_to_lon_deg("00316260").has_value());
    EXPECT_FALSE(flarm_to_lat_deg("5050460NX").has_value());
}

TEST(Coord, ParseRejectsBadHemisphere) {
    EXPECT_FALSE(flarm_to_lat_deg("5050460E").has_value());
    EXPECT_FALSE(flarm_to_lon_deg("00316260N").has_value());
}

TEST(Coord, ParseRejectsNonDigit) {
    EXPECT_FALSE(flarm_to_lat_deg("5X50460N").has_value());
    EXPECT_FALSE(flarm_to_lon_deg("0X316260E").has_value());
}

TEST(Coord, ParseRejectsMinutesOverflow) {
    EXPECT_FALSE(flarm_to_lat_deg("5060000N").has_value());  // 60 min
    EXPECT_FALSE(flarm_to_lon_deg("00360000E").has_value());
}

TEST(Coord, CarryOnRoundingUp) {
    // 50.99999999 -> lround would push minutes past 60000; expect carry.
    const auto s = lat_deg_to_flarm(50.99999999);
    EXPECT_EQ(s, "5100000N");
}
