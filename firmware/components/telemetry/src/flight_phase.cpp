#include "telemetry/flight_phase.hpp"

namespace telemetry {

void FlightPhase::update(double gs_kmh, bool fix_valid, std::int64_t now_ms) {
    if (!fix_valid) return;

    if (gs_kmh > kTakeoffKmh) {
        if (fast_since_ < 0) fast_since_ = now_ms;
        if (!airborne_ && now_ms - fast_since_ >= kTakeoffHoldMs) {
            airborne_ = true;
            landed_   = false;
        }
    } else {
        fast_since_ = -1;
    }

    if (gs_kmh < kLandedKmh) {
        if (slow_since_ < 0) slow_since_ = now_ms;
        if (airborne_ && now_ms - slow_since_ >= kLandedHoldMs) {
            airborne_  = false;
            landed_    = true;
            landed_ms_ = slow_since_;
        }
    } else {
        slow_since_ = -1;
    }
}

}  // namespace telemetry
