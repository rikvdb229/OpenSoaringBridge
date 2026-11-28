#include <gtest/gtest.h>

#include "telemetry/flight_phase.hpp"

using telemetry::FlightPhase;

namespace {

// Feed a constant speed once a second from t0 to t1 (inclusive), in ms.
void run(FlightPhase& f, double kmh, std::int64_t t0, std::int64_t t1, bool fix = true) {
    for (std::int64_t t = t0; t <= t1; t += 1000) f.update(kmh, fix, t);
}

}  // namespace

TEST(FlightPhase, StartsOnTheGround) {
    FlightPhase f;
    EXPECT_FALSE(f.airborne());
    EXPECT_FALSE(f.landed());
}

TEST(FlightPhase, TakeoffNeedsTenSecondsFast) {
    FlightPhase f;
    run(f, 90, 0, 9'000);
    EXPECT_FALSE(f.airborne());
    run(f, 90, 10'000, 10'000);
    EXPECT_TRUE(f.airborne());
}

TEST(FlightPhase, ShortBurstIsNotATakeoff) {
    FlightPhase f;
    run(f, 90, 0, 5'000);
    run(f, 30, 6'000, 8'000);   // drops below 50 km/h: the run restarts
    run(f, 90, 9'000, 17'000);
    EXPECT_FALSE(f.airborne());
}

TEST(FlightPhase, LandingNeedsAMinuteSlow) {
    FlightPhase f;
    run(f, 100, 0, 600'000);            // flight
    run(f, 5, 601'000, 660'000);        // 59 s on the ground
    EXPECT_FALSE(f.landed());
    run(f, 5, 661'000, 661'000);        // 60 s
    EXPECT_TRUE(f.landed());
    EXPECT_FALSE(f.airborne());
    EXPECT_EQ(f.landed_ms(), 601'000);  // when the slow run began
}

TEST(FlightPhase, ThermallingSlowlyIsNotALanding) {
    FlightPhase f;
    run(f, 100, 0, 60'000);
    run(f, 60, 61'000, 400'000);        // slow but above 10 km/h
    EXPECT_TRUE(f.airborne());
    EXPECT_FALSE(f.landed());
}

TEST(FlightPhase, NoLandingWithoutAFlight) {
    FlightPhase f;
    run(f, 0, 0, 600'000);
    EXPECT_FALSE(f.landed());
}

TEST(FlightPhase, LostFixDoesNotAdvanceTimers) {
    FlightPhase f;
    run(f, 90, 0, 5'000);
    run(f, 90, 6'000, 60'000, /*fix=*/false);
    EXPECT_FALSE(f.airborne());
}

TEST(FlightPhase, SecondTakeoffClearsLanded) {
    FlightPhase f;
    run(f, 100, 0, 60'000);
    run(f, 0, 61'000, 130'000);
    ASSERT_TRUE(f.landed());
    run(f, 100, 131'000, 141'000);
    EXPECT_TRUE(f.airborne());
    EXPECT_FALSE(f.landed());
}
