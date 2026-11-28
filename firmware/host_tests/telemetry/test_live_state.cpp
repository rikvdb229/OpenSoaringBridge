#include <gtest/gtest.h>

#include "telemetry/live_state.hpp"

using namespace telemetry;

TEST(LiveState, StartsOffline) {
    Telemetry t;
    EXPECT_EQ(t.classify_link(1'000'000, /*bincom=*/false), LinkMode::Offline);
    EXPECT_EQ(t.state().nmea_lines_total, 0u);
}

TEST(LiveState, GoesNmeaOnFirstLine) {
    Telemetry t;
    t.on_line("$PFLAU,0,1,1,1,0,,,,,*47", 5'000'000);
    EXPECT_EQ(t.classify_link(5'500'000, false), LinkMode::Nmea);
    EXPECT_EQ(t.state().nmea_lines_total, 1u);
    EXPECT_EQ(t.state().last_line_us, 5'000'000);
    EXPECT_EQ(t.state().pflau_power_ok, 1);
}

TEST(LiveState, StalesAfterTimeout) {
    Telemetry t;
    t.on_line("$PFLAU,0,1,1,1,0,,,,,*47", 0);
    EXPECT_EQ(t.classify_link(2'000'000, false), LinkMode::Nmea);
    EXPECT_EQ(t.classify_link(10'000'000, false), LinkMode::Offline);
}

TEST(LiveState, BincomOverridesEverything) {
    Telemetry t;
    t.on_line("$PFLAU,0,1,1,1,0,,,,,*47", 1'000'000);
    EXPECT_EQ(t.classify_link(1'500'000, /*bincom=*/true), LinkMode::Bincom);
}

TEST(LiveState, GpggaPopulatesPosition) {
    Telemetry t;
    t.on_line("$GPGGA,123519,5050.4768,N,00316.2666,E,1,8,0.9,42.0,M,47.0,M,,*5B", 2'000'000);
    const auto& s = t.state();
    EXPECT_EQ(s.gps_fix_quality, 1);
    EXPECT_EQ(s.gps_sats, 8);
    EXPECT_NEAR(s.lat_deg, 50.84128, 1e-4);
    EXPECT_NEAR(s.lon_deg, 3.27111, 1e-4);
    EXPECT_NEAR(s.alt_m, 42.0, 1e-3);
    EXPECT_EQ(s.last_gpgga_us, 2'000'000);
}

TEST(LiveState, GprmcUpdatesTrackAndSpeed) {
    Telemetry t;
    t.on_line("$GPRMC,123519,A,5050.4768,N,00316.2666,E,22.4,84.4,230325,,,A*77", 3'000'000);
    const auto& s = t.state();
    EXPECT_NEAR(s.gs_knots, 22.4, 1e-3);
    EXPECT_NEAR(s.track_deg, 84.4, 1e-3);
    EXPECT_NEAR(s.lat_deg, 50.84128, 1e-4);
}

TEST(LiveState, UnknownSentenceStillCounts) {
    Telemetry t;
    t.on_line("$PGRMZ,150,F*00", 7'000'000);
    EXPECT_EQ(t.state().nmea_lines_total, 1u);
    EXPECT_EQ(t.state().last_line_us, 7'000'000);
    // No field mutation expected.
    EXPECT_EQ(t.state().gps_fix_quality, 0);
    EXPECT_EQ(t.classify_link(8'000'000, false), LinkMode::Nmea);
}

TEST(LiveState, GpggaPrefersOverPflauGpsHint) {
    Telemetry t;
    // PFLAU says gps=1 -> fallback sets fix_quality=1.
    t.on_line("$PFLAU,0,1,1,1,0,,,,,*47", 1);
    EXPECT_EQ(t.state().gps_fix_quality, 1);
    // Then GGA arrives with fix_quality=2 (DGPS). Our LiveState should reflect GGA's value.
    t.on_line("$GPGGA,123519,5050.4768,N,00316.2666,E,2,10,0.5,42.0,M,47.0,M,,*5B", 2);
    EXPECT_EQ(t.state().gps_fix_quality, 2);
    // Later PFLAU with gps=0 must NOT overwrite the GGA-sourced quality.
    t.on_line("$PFLAU,0,1,0,1,0,,,,,*47", 3);
    EXPECT_EQ(t.state().gps_fix_quality, 2);
}

TEST(LiveState, ResetClears) {
    Telemetry t;
    t.on_line("$PFLAU,0,1,1,1,0,,,,,*47", 1);
    t.reset();
    EXPECT_EQ(t.state().nmea_lines_total, 0u);
    EXPECT_EQ(t.state().last_line_us, 0);
    EXPECT_EQ(t.classify_link(2, false), LinkMode::Offline);
}
