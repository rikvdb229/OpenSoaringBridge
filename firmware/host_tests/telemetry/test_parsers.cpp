#include <gtest/gtest.h>

#include "telemetry/parsers.hpp"

using namespace telemetry;

TEST(Pflau, BasicFields) {
    const auto r = parse_pflau("$PFLAU,2,1,1,1,0,230,1,0,100,AABBCC*47");
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r->rx, 2);
    EXPECT_EQ(r->tx, 1);
    EXPECT_EQ(r->gps, 1);
    EXPECT_EQ(r->power, 1);
    EXPECT_EQ(r->alarm_level, 0);
}

TEST(Pflau, QuietSentence) {
    // FLARM-alone with no traffic: rx=0, all zero.
    const auto r = parse_pflau("$PFLAU,0,1,1,1,0,,,,,*47");
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r->rx, 0);
    EXPECT_EQ(r->alarm_level, 0);
}

TEST(Pflau, RejectNonPflau) {
    EXPECT_FALSE(parse_pflau("$GPGGA,123,...*00").has_value());
    EXPECT_FALSE(parse_pflau("PFLAU,0,1,1,1,0").has_value());  // no leading $
    EXPECT_FALSE(parse_pflau("").has_value());
}

TEST(Gpgga, ValidFix) {
    // European example: 50.84128N 3.27111E, 8 sats, alt 42.0 m
    const auto r = parse_gpgga("$GPGGA,123519,5050.4768,N,00316.2666,E,1,8,0.9,42.0,M,47.0,M,,*5B");
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r->fix_quality, 1);
    EXPECT_EQ(r->sats, 8);
    EXPECT_NEAR(r->hdop, 0.9, 1e-6);
    EXPECT_TRUE(r->has_position);
    EXPECT_NEAR(r->lat_deg, 50.84128, 1e-4);
    EXPECT_NEAR(r->lon_deg, 3.27111, 1e-4);
    EXPECT_TRUE(r->has_altitude);
    EXPECT_NEAR(r->alt_m, 42.0, 1e-3);
}

TEST(Gpgga, NoFixLeavesPositionUnset) {
    // fix_quality = 0 -> has_position stays false even if fields look plausible.
    const auto r = parse_gpgga("$GPGGA,123519,,,,,0,00,99.99,,M,,M,,*66");
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r->fix_quality, 0);
    EXPECT_EQ(r->sats, 0);
    EXPECT_FALSE(r->has_position);
    EXPECT_FALSE(r->has_altitude);
}

TEST(Gpgga, AcceptsGnTalker) {
    // Multi-GNSS FLARMs emit $GNGGA; parser should accept.
    const auto r = parse_gpgga("$GNGGA,123519,5050.4768,N,00316.2666,E,1,8,0.9,42.0,M,47.0,M,,*45");
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r->sats, 8);
}

TEST(Gpgga, SouthernAndWesternHemispheres) {
    const auto r = parse_gpgga("$GPGGA,000000,3357.000,S,11824.480,W,1,5,1.2,50.0,M,,M,,*00");
    ASSERT_TRUE(r.has_value());
    EXPECT_NEAR(r->lat_deg, -33.9500, 1e-4);
    EXPECT_NEAR(r->lon_deg, -118.408, 1e-3);
}

TEST(Gprmc, ActiveFix) {
    const auto r = parse_gprmc("$GPRMC,123519,A,5050.4768,N,00316.2666,E,22.4,84.4,230325,,,A*77");
    ASSERT_TRUE(r.has_value());
    EXPECT_TRUE(r->active);
    EXPECT_NEAR(r->lat_deg, 50.84128, 1e-4);
    EXPECT_NEAR(r->lon_deg, 3.27111, 1e-4);
    EXPECT_NEAR(r->gs_knots, 22.4, 1e-3);
    EXPECT_NEAR(r->track_deg, 84.4, 1e-3);
    EXPECT_EQ(r->utc_time, "123519");
    EXPECT_EQ(r->utc_date, "230325");
}

TEST(Gprmc, VoidFixLeavesPositionZero) {
    const auto r = parse_gprmc("$GPRMC,123519,V,,,,,,,230325,,,N*00");
    ASSERT_TRUE(r.has_value());
    EXPECT_FALSE(r->active);
    EXPECT_EQ(r->lat_deg, 0.0);
    EXPECT_EQ(r->lon_deg, 0.0);
}

TEST(Gprmc, RejectsNonRmc) {
    EXPECT_FALSE(parse_gprmc("$GPGGA,123,...*00").has_value());
    EXPECT_FALSE(parse_gprmc("$PFLAU,0,1,1,1,0").has_value());
}

TEST(Gprmb, ActiveSentenceParses) {
    // Active go-to waypoint "WP3" at range 12.34 nm, bearing 75.0°.
    const auto r = parse_gprmb(
        "$GPRMB,A,0.66,L,003,004,4917.24,N,12309.57,W,12.34,75.0,10.5,V*00");
    ASSERT_TRUE(r.has_value());
    EXPECT_TRUE(r->active);
    EXPECT_EQ(r->dest_id, "004");
    EXPECT_TRUE(r->has_range);
    EXPECT_NEAR(r->range_nm, 12.34, 1e-6);
    EXPECT_TRUE(r->has_bearing);
    EXPECT_NEAR(r->bearing_deg, 75.0, 1e-6);
}

TEST(Gprmb, VoidSentenceParses) {
    // V-status RMB — arbiter wants to know it's a real sentence but active=false.
    const auto r = parse_gprmb("$GPRMB,V,,,,,,,,,,,,V*00");
    ASSERT_TRUE(r.has_value());
    EXPECT_FALSE(r->active);
    EXPECT_FALSE(r->has_range);
    EXPECT_FALSE(r->has_bearing);
}

TEST(Gprmb, RejectsNonRmb) {
    EXPECT_FALSE(parse_gprmb("$GPRMC,123519,A,,,,,,,230325,,,A*00").has_value());
    EXPECT_FALSE(parse_gprmb("$PFLAU,0,1,1,1,0").has_value());
    EXPECT_FALSE(parse_gprmb("").has_value());
}
