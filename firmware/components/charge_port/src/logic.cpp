#include "charge_port/logic.hpp"

#include <cstdio>

namespace charge_port {

Controller::Controller(Board board, bool user_enabled, Limits limits)
    : lim_(limits) {
    st_.control      = board.control;
    st_.sense        = board.fault;
    st_.vsense       = board.vbus;
    st_.user_enabled = user_enabled;
    st_.enabled      = effective();
}

void Controller::set_user_enabled(bool on) {
    if (on && !st_.user_enabled) {
        st_.fault_backoff = false;
        backoff_since_    = -1;
        fault_since_      = -1;
        st_.brownout_hold = false;
        brownout_since_   = -1;
    }
    st_.user_enabled = on;
    st_.enabled      = effective();
}

void Controller::hold_after_brownout(std::int64_t now_ms) {
    if (!st_.control) return;
    st_.brownout_hold = true;
    brownout_since_   = now_ms;
    st_.enabled       = effective();
}

const Status& Controller::update(const Sample& s) {
    const bool was_enabled = st_.enabled;

    // Same debounce as the V3.1 poller: two agreeing samples change the state.
    if (s.fault_low == prev_fault_low_) st_.fault = s.fault_low && st_.sense;
    prev_fault_low_ = s.fault_low;

    st_.usb_host   = s.usb_host;
    st_.die_valid  = s.die_valid;
    st_.die_c      = s.die_valid ? s.die_c : 0.0f;
    // VBUS only counts if something drove USB_VBUS while it was sampled: U2
    // (EN on for the poll interval) or a USB host. With the port off, D6's
    // reverse leakage lifts the floating node towards +5V when the board is
    // hot (just when thermal shedding has turned the port off), so that
    // reading is dropped rather than reported as a port voltage.
    st_.vbus_valid = st_.vsense && s.vbus_valid && (was_enabled || s.usb_host);
    st_.vbus_v     = st_.vbus_valid ? s.vbus_v : 0.0f;

    const bool vbus_up = st_.vbus_valid && s.vbus_v >= lim_.short_v;
    st_.at_limit = st_.fault && !s.usb_host && vbus_up;

    // EN was on for the whole poll interval, FAULT# is quiet, yet no volts.
    const bool no_output = was_enabled && st_.vbus_valid && !s.fault_low
                        && s.vbus_v < lim_.no_output_v;
    if (no_output == prev_no_output_) st_.no_output = no_output;
    prev_no_output_ = no_output;

    if (st_.control) {
        update_thermal(s);
        if (st_.sense) update_backoff(s, was_enabled);
        if (st_.brownout_hold && s.now_ms - brownout_since_ >= lim_.brownout_hold_ms) {
            st_.brownout_hold = false;
            brownout_since_   = -1;
        }
    }
    st_.host_off = st_.control && s.usb_host;
    st_.enabled  = effective();
    return st_;
}

void Controller::update_thermal(const Sample& s) {
    // No reading: fail open (back to the user setting), like the hardware
    // does without firmware.
    if (!s.die_valid) {
        st_.thermal_shed = false;
        hot_since_ = cool_since_ = -1;
        return;
    }
    if (!st_.thermal_shed) {
        if (s.die_c < lim_.shed_c) {
            hot_since_ = -1;
            return;
        }
        if (hot_since_ < 0) hot_since_ = s.now_ms;
        if (s.now_ms - hot_since_ >= lim_.shed_hold_ms) {
            st_.thermal_shed = true;
            hot_since_  = -1;
            cool_since_ = -1;
        }
        return;
    }
    if (s.die_c > lim_.restore_c) {
        cool_since_ = -1;
        return;
    }
    if (cool_since_ < 0) cool_since_ = s.now_ms;
    if (s.now_ms - cool_since_ >= lim_.restore_hold_ms) {
        st_.thermal_shed = false;
        cool_since_ = -1;
    }
}

void Controller::update_backoff(const Sample& s, bool was_enabled) {
    if (st_.fault_backoff) {
        if (s.now_ms - backoff_since_ >= lim_.backoff_ms) {
            st_.fault_backoff = false;
            backoff_since_    = -1;
        }
        fault_since_ = -1;
        return;
    }
    // With VBUS: only a fault that has pulled the port down counts, and it
    // trips fast. Without: any fault counts, so wait long enough that a
    // phone at the limit usually shows a gap first.
    const bool shorted = st_.vbus_valid ? s.vbus_v < lim_.short_v : true;
    const std::int64_t trip_ms = st_.vbus_valid ? lim_.short_trip_ms : lim_.fault_trip_ms;
    // Only a port that was switched on while sampled can be "in fault".
    if (!was_enabled || s.usb_host || !s.fault_low || !shorted) {
        fault_since_ = -1;
        return;
    }
    if (fault_since_ < 0) fault_since_ = s.now_ms;
    if (s.now_ms - fault_since_ >= trip_ms) {
        st_.fault_backoff = true;
        backoff_since_    = s.now_ms;
        fault_since_      = -1;
    }
}

bool Controller::effective() const {
    if (!st_.control) return true;
    return st_.user_enabled && !st_.thermal_shed && !st_.fault_backoff && !st_.host_off
        && !st_.brownout_hold;
}

std::string to_json(const Status& s) {
    auto b = [](bool v) { return v ? "true" : "false"; };
    // vbus_valid is already false for a reading taken with the port off.
    char vbus[16] = "null";
    if (s.vbus_valid) std::snprintf(vbus, sizeof(vbus), "%.2f", static_cast<double>(s.vbus_v));
    char die[16] = "null";
    if (s.die_valid) std::snprintf(die, sizeof(die), "%.1f", static_cast<double>(s.die_c));
    char buf[384];
    std::snprintf(buf, sizeof(buf),
                  R"({"control":%s,"sense":%s,"vsense":%s,"user_on":%s,"thermal_off":%s,)"
                  R"("backoff":%s,"host_off":%s,"brownout_off":%s,"on":%s,"fault":%s,)"
                  R"("at_limit":%s,"no_output":%s,"usb_host":%s,"vbus_v":%s,"die_c":%s})",
                  b(s.control), b(s.sense), b(s.vsense), b(s.user_enabled),
                  b(s.thermal_shed), b(s.fault_backoff), b(s.host_off),
                  b(s.brownout_hold), b(s.enabled),
                  b(s.fault), b(s.at_limit), b(s.no_output), b(s.usb_host), vbus, die);
    return buf;
}

}  // namespace charge_port
