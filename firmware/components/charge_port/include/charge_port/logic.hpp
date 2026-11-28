#pragma once

// Pure (hardware-free) policy for the USB-A phone-charge port: U2 AP22653
// current-limit switch, EN on CHG_EN (V3.2 rev d: IO40, active-high, R19 10k
// pull-up), FAULT# on CHARGE_FAULT (V3.1+: IO38, active-low, R5 10k pull-up)
// and the port voltage on VBUS_SENSE (V3.2 rev d: IO2 / ADC1_CH1, USB_VBUS
// through a 100k/100k divider). Everything is a function of (sample, time) so
// the host tests can drive it without GPIOs, the ADC, the temperature sensor
// or FreeRTOS.
//
// The port is on unless one of five things turns it off:
//   1. the user setting (NVS cfb_cfg:chg_en, portal toggle);
//   2. thermal shedding on the ESP32-S3 die temperature;
//   3. a fault back-off after a short / hard overload;
//   4. a USB host on the ESP32 (SW1 in PROG), so U2 cannot drive the board's
//      +5V into the host's VBUS when P1 is also connected;
//   5. a hold after a brown-out reset. On a nearly empty supply (about
//      7.6–8 V at P1) a charging phone pulls the 12 → 5 V buck into its UVLO
//      and the ESP32 resets; R19 turns the port back on at reset, so without
//      the hold it loops (V4.0 power simulation, observation O1).
// Without the EN line (V3.1 and older) the port is always on and the
// controller only reports what it can see.

#include <cstdint>
#include <string>

namespace charge_port {

// Thresholds. Die temperature is the ESP32-S3 internal sensor (±2 °C class in
// the 20..100 °C range the driver selects), not the module ambient. The die
// runs roughly 15–25 °C above the air inside the box with the WiFi AP up.
//
// - Shed at 85 °C die: the box is then around 60–70 °C, at or just past the
//   N16R8's 65 °C non-ECC rating and well under the 85 °C it gets with PSRAM
//   ECC (enabled in sdkconfig.defaults). Dropping the ~1 W of charging cools
//   the box by roughly 9 °C (2026-08-09 thermal audit).
// - Restore at 75 °C: the 10 °C band is about what charging adds, so turning
//   it back on does not simply re-trip.
// - The hold times stop a single noisy sample from switching the port and
//   space out cycles. The enclosure's time constant is many minutes anyway.
//
// FAULT# is asserted for the whole time U2 limits current, and for
// over-temperature and reverse voltage (OUT > IN). It says *that* U2 is
// limiting; VBUS says *how hard*:
// - FAULT# low, VBUS >= short_v: a phone at the ~1 A limit. Phones regulating
//   their input current hold VBUS around 4.4–4.6 V. Keep charging.
// - FAULT# low, VBUS <  short_v: a short or hard overload. U2 then drops more
//   than 1 V at 1 A (> 1 W inside the box) or cycles in thermal shutdown.
//   Back off after short_trip_ms of it without a break.
// - FAULT# high, EN on, VBUS < no_output_v: the port should be live but has
//   no voltage (U2 or EN-line fault). Report only.
// Without a VBUS reading the controller falls back to FAULT# alone, which
// cannot tell a phone at the limit from a short, so it waits fault_trip_ms.
struct Limits {
    float        shed_c          = 85.0f;
    float        restore_c       = 75.0f;
    std::int64_t shed_hold_ms    = 10'000;
    std::int64_t restore_hold_ms = 120'000;
    float        short_v         = 4.0f;
    std::int64_t short_trip_ms   = 5'000;
    float        no_output_v     = 1.0f;
    std::int64_t fault_trip_ms   = 60'000;  // FAULT#-only fallback
    std::int64_t backoff_ms      = 300'000;
    // After a brown-out reset. Long enough that a dying battery does not
    // reboot the bridge every few seconds; a battery that recovered (engine
    // start, charger plugged in) gets the port back after this.
    std::int64_t brownout_hold_ms = 300'000;
};

// Which lines this board has (and, for the ADC, whether it came up).
struct Board {
    bool control = false;  // CHG_EN (V3.2 rev d)
    bool fault   = false;  // FAULT# (V3.1+)
    bool vbus    = false;  // VBUS_SENSE (V3.2 rev d)
};

// One poll of the hardware.
struct Sample {
    std::int64_t now_ms     = 0;
    bool         fault_low  = false;  // raw FAULT# level is low (asserted)
    // A USB host is attached to the ESP32 (SW1 in PROG). Then USB-A is the
    // programming link, not a charge port, and the port is held off while
    // it lasts: with P1 also connected, U2 would otherwise back-feed the
    // host's VBUS. With no 12 V, U2 sees OUT > IN through D6 and FAULT#
    // reads low by design, so faults are not alarmed and do not count
    // towards a back-off.
    bool         usb_host   = false;
    bool         die_valid  = false;  // false: sensor absent or read failed
    float        die_c      = 0.0f;
    bool         vbus_valid = false;  // false: no divider or ADC read failed
    float        vbus_v     = 0.0f;   // USB_VBUS, already scaled by the divider
};

struct Status {
    bool  control       = false;  // board has the EN line
    bool  sense         = false;  // board has the FAULT# line
    bool  vsense        = false;  // board has VBUS_SENSE and the ADC is up
    bool  user_enabled  = true;   // the persisted setting
    bool  thermal_shed  = false;
    bool  fault_backoff = false;
    bool  host_off      = false;  // held off because a USB host is attached
    bool  brownout_hold = false;  // held off after a brown-out reset
    bool  enabled       = true;   // EN as driven; always true without control
    bool  fault         = false;  // FAULT# asserted, debounced (2 samples)
    bool  at_limit      = false;  // fault with VBUS still up: a phone at ~1 A
    bool  no_output     = false;  // EN on, no fault, but no VBUS (2 samples)
    bool  usb_host      = false;
    bool  die_valid     = false;
    float die_c         = 0.0f;
    // A port-voltage reading taken with the port on (or driven by a USB
    // host). With U2 off, USB_VBUS floats behind R20/R21 and D6's reverse
    // leakage lifts it towards +5V when the board is hot, so a reading then
    // means nothing and is dropped.
    bool  vbus_valid    = false;
    float vbus_v        = 0.0f;

    // Status-LED alarm. Not for a phone at the limit, nor for the expected
    // PROG-mode reverse-voltage fault. A brown-out hold is one: the supply
    // is too weak, and it says why the phone stopped charging.
    bool alarm() const {
        return fault_backoff || brownout_hold || no_output
            || (fault && !usb_host && !at_limit);
    }
};

class Controller {
public:
    explicit Controller(Board board, bool user_enabled = true, Limits limits = {});

    // Applies at once. Turning the port back on also clears an active fault
    // back-off (a manual retry); it does not override thermal shedding.
    void set_user_enabled(bool on);

    // The bridge restarted from a brown-out: keep the port off for
    // brownout_hold_ms from now_ms. Turning the user setting off and on
    // ends it early, like a fault back-off. No-op without the EN line.
    void hold_after_brownout(std::int64_t now_ms);

    const Status& update(const Sample& s);
    const Status& status() const { return st_; }
    const Limits& limits() const { return lim_; }

private:
    void update_thermal(const Sample& s);
    void update_backoff(const Sample& s, bool was_enabled);
    bool effective() const;

    Limits       lim_;
    Status       st_;
    bool         prev_fault_low_ = false;
    bool         prev_no_output_ = false;
    std::int64_t hot_since_      = -1;
    std::int64_t cool_since_     = -1;
    std::int64_t fault_since_    = -1;
    std::int64_t backoff_since_  = -1;
    std::int64_t brownout_since_ = -1;
};

// The "charge" object for /ws status and /api/status, e.g.
// {"control":true,"sense":true,"vsense":true,"user_on":true,
//  "thermal_off":false,"backoff":false,"host_off":false,
//  "brownout_off":false,"on":true,
//  "fault":false,"at_limit":false,"no_output":false,"usb_host":false,
//  "vbus_v":5.07,"die_c":47.5}
// vbus_v / die_c are null when there is no valid reading; vbus_v is also
// null while the port is off (see Status::vbus_valid).
std::string to_json(const Status& s);

}  // namespace charge_port
