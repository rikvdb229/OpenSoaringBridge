#pragma once

#include <cstdint>

// Takeoff / landing detection from GPS ground speed, for the portal's
// "Landed — save today's flight" card (portal redesign, decided 2026-11-11).
// Pure: fed with (ground speed, fix valid, time), no clock of its own.
//
//   airborne  after ground speed > kTakeoffKmh for kTakeoffHoldMs
//   landed    after airborne, ground speed < kLandedKmh for kLandedHoldMs;
//             landed_ms is when the speed first dropped below kLandedKmh
//   a new takeoff clears "landed"
//
// Samples without a valid fix are ignored and do not advance either timer.
// Known limit: a car retrieve faster than 50 km/h for 10 s also counts as a
// flight (owner question in the redesign proposal).

namespace telemetry {

class FlightPhase {
public:
    static constexpr double       kTakeoffKmh    = 50.0;
    static constexpr double       kLandedKmh     = 10.0;
    static constexpr std::int64_t kTakeoffHoldMs = 10'000;
    static constexpr std::int64_t kLandedHoldMs  = 60'000;

    void update(double gs_kmh, bool fix_valid, std::int64_t now_ms);

    bool         airborne()  const { return airborne_; }
    bool         landed()    const { return landed_; }
    std::int64_t landed_ms() const { return landed_ms_; }  // valid when landed()

private:
    bool         airborne_   = false;
    bool         landed_     = false;
    std::int64_t fast_since_ = -1;   // start of the current > kTakeoffKmh run
    std::int64_t slow_since_ = -1;   // start of the current < kLandedKmh run
    std::int64_t landed_ms_  = 0;
};

}  // namespace telemetry
