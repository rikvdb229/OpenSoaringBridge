#include <gtest/gtest.h>

#include <cmath>

#include "telemetry/nav.hpp"

using namespace telemetry;

namespace {

LiveState fix_at(double lat, double lon, double gs = 0.0, double track = 0.0) {
    LiveState s{};
    s.gps_fix_quality = 1;
    s.gps_sats        = 8;
    s.lat_deg         = lat;
    s.lon_deg         = lon;
    s.gs_knots        = gs;
    s.track_deg       = track;
    return s;
}

}  // namespace

TEST(NavMath, BearingNorth) {
    // A point due north is bearing 0.
    EXPECT_NEAR(bearing_deg(50.0, 4.0, 51.0, 4.0), 0.0, 0.01);
}

TEST(NavMath, BearingEast) {
    // Due east ~ 90 deg at mid latitudes (won't be exact because of the
    // great circle, but very close for small dlon).
    EXPECT_NEAR(bearing_deg(50.0, 4.0, 50.0, 4.01), 90.0, 0.01);
}

TEST(NavMath, BearingSouth) {
    EXPECT_NEAR(bearing_deg(50.0, 4.0, 49.0, 4.0), 180.0, 0.01);
}

TEST(NavMath, BearingWestWrapsTo270) {
    EXPECT_NEAR(bearing_deg(50.0, 4.0, 50.0, 3.99), 270.0, 0.01);
}

TEST(NavMath, DistanceSelf) {
    EXPECT_NEAR(distance_nm(50.0, 4.0, 50.0, 4.0), 0.0, 1e-6);
}

TEST(NavMath, DistanceOneDegLat) {
    // 1 degree of latitude ~ 60 nautical miles.
    EXPECT_NEAR(distance_nm(50.0, 4.0, 51.0, 4.0), 60.0, 0.5);
}

TEST(NavMath, DistanceFlandersExample) {
    // Mock GPS location from the BLE emulator (51.24, 5.358) to a target
    // 10 km NE (~5.4 nm). Verify via independent calc: 10 km = 5.3996 nm.
    const double d = distance_nm(51.2400, 5.3580, 51.2990, 5.4697);  // ~10 km NE
    EXPECT_NEAR(d, 5.4, 0.1);
}

TEST(Gprmb, InactiveTargetReturnsEmptyByDefault) {
    NavTarget t{};  // active=false
    auto s = fix_at(50.0, 4.0);
    EXPECT_EQ(build_gprmb(s, t), "");
}

TEST(Gprmb, ForceVoidProducesSkeletonSentence) {
    NavTarget t{};
    auto s = fix_at(50.0, 4.0);
    auto out = build_gprmb(s, t, /*force_void=*/true);
    EXPECT_NE(out.find("$GPRMB,V,"), std::string::npos);
    EXPECT_NE(out.find(",V,N"), std::string::npos);
}

TEST(Gprmb, InactiveWithNoFixIsVoidOnForce) {
    NavTarget t{.name = "HOME", .lat_deg = 51.0, .lon_deg = 4.5, .active = true};
    LiveState s{};  // no fix
    auto out = build_gprmb(s, t, /*force_void=*/true);
    EXPECT_EQ(out.substr(0, 11), "$GPRMB,V,,,");
}

TEST(Gprmb, ActiveSentenceShape) {
    NavTarget t{.name = "HOME", .lat_deg = 51.0, .lon_deg = 4.5, .active = true};
    auto s = fix_at(50.0, 4.0, /*gs=*/50.0, /*track=*/45.0);
    auto out = build_gprmb(s, t);
    ASSERT_FALSE(out.empty());
    EXPECT_EQ(out.substr(0, 10), "$GPRMB,A,0");  // status A, xte 0.00
    EXPECT_NE(out.find(",HOME,"), std::string::npos);
    EXPECT_NE(out.find(",N,"), std::string::npos);  // lat hemisphere
    EXPECT_NE(out.find(",E,"), std::string::npos);  // lon hemisphere
    EXPECT_EQ(out.back(), 'A');  // mode indicator
}

TEST(Gprmb, NameSanitised) {
    NavTarget t{.name = "BA,D*EGG", .lat_deg = 51.0, .lon_deg = 4.5, .active = true};
    auto s = fix_at(50.0, 4.0);
    auto out = build_gprmb(s, t);
    // Commas and stars stripped from the name to keep the sentence parseable.
    EXPECT_NE(out.find(",BADEGG,"), std::string::npos);
    EXPECT_EQ(out.find("BA,D"), std::string::npos);
}

TEST(Gprmb, DistanceAndBearingRoughlyCorrect) {
    // Position at 50 N 4 E, target due north at 51 N 4 E. Bearing 0, dist ~60 nm.
    NavTarget t{.name = "NORTH", .lat_deg = 51.0, .lon_deg = 4.0, .active = true};
    auto s = fix_at(50.0, 4.0, /*gs=*/60.0, /*track=*/0.0);
    auto out = build_gprmb(s, t);
    ASSERT_FALSE(out.empty());
    // range field ~60.0; bearing ~0.0.
    EXPECT_NE(out.find(",60.0,0.0,"), std::string::npos);
    // Closing speed ~60 when track matches bearing.
    // (allow for approximation — the 60.0 appears twice: once as range,
    //  once as closing, so check the full tail)
    EXPECT_NE(out.find(",60.0,0.0,60.0,V,A"), std::string::npos);
}

TEST(Gprmb, ClosingSpeedNegativeWhenFlyingAway) {
    NavTarget t{.name = "N", .lat_deg = 51.0, .lon_deg = 4.0, .active = true};
    // Flying south (track 180) while target is north -> closing negative.
    auto s = fix_at(50.0, 4.0, /*gs=*/60.0, /*track=*/180.0);
    auto out = build_gprmb(s, t);
    ASSERT_FALSE(out.empty());
    EXPECT_NE(out.find(",-60.0,V,A"), std::string::npos);
}

TEST(Gprmb, ArrivedFlagWhenVeryClose) {
    NavTarget t{.name = "HERE", .lat_deg = 50.0000001, .lon_deg = 4.0000001,
                .active = true};
    auto s = fix_at(50.0, 4.0);
    auto out = build_gprmb(s, t);
    ASSERT_FALSE(out.empty());
    // Last two chars before the end are ",A,A" (arrived + mode).
    EXPECT_NE(out.find(",A,A"), std::string::npos);
}

TEST(TargetStore, SetGetRoundTrip) {
    set_target(NavTarget{.name = "ABC", .lat_deg = 52.5, .lon_deg = 13.4,
                         .active = true});
    auto t = get_target();
    EXPECT_EQ(t.name, "ABC");
    EXPECT_NEAR(t.lat_deg, 52.5, 1e-9);
    EXPECT_NEAR(t.lon_deg, 13.4, 1e-9);
    EXPECT_TRUE(t.active);

    set_target(NavTarget{});  // reset so other tests see inactive
    auto t2 = get_target();
    EXPECT_FALSE(t2.active);
}

// A position that stopped arriving must not keep the Goto "valid".
TEST(Gprmb, OldPositionGivesTheVoidSentence) {
    NavTarget t{};
    t.active = true; t.lat_deg = 51.3972; t.lon_deg = 4.9683; t.name = "WEELDE";
    auto s = fix_at(51.2369, 5.3578);
    s.last_gpgga_us = 100'000'000;

    auto fresh = build_gprmb(drop_stale_fix(s, 102'000'000), t, /*force_void=*/true);
    EXPECT_NE(fresh.find("$GPRMB,A,"), std::string::npos);

    auto old = build_gprmb(drop_stale_fix(s, 106'000'000), t, /*force_void=*/true);
    EXPECT_NE(old.find("$GPRMB,V,"), std::string::npos);
    EXPECT_EQ(old.find("WEELDE"), std::string::npos);
}

TEST(Gprmb, NoPositionEverGivesTheVoidSentence) {
    NavTarget t{};
    t.active = true; t.lat_deg = 51.0; t.lon_deg = 5.0;
    auto s = fix_at(51.2369, 5.3578);
    s.last_gpgga_us = 0;
    auto out = build_gprmb(drop_stale_fix(s, 50'000'000), t, /*force_void=*/true);
    EXPECT_NE(out.find("$GPRMB,V,"), std::string::npos);
}
