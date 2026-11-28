#pragma once

// Pure (hardware-free) logic behind the two LEDs and the V3.2 recovery
// button. Everything here is a function of (input, time) or (pattern, tick),
// so the host tests can drive it without GPIOs or FreeRTOS.
//
// The rule the pilot is told: green means it works, red means something
// needs attention.
//   Green (WIFI_LED):   slow blink = on, waiting for a phone or tablet;
//                       steady = a device is connected;
//                       quick flicker = busy, do not switch off.
//   Red (STATUS_LED):   off = fine; slow blink = no FLARM data;
//                       three short flashes = USB charge-port fault.
//   Recovery button:    takes over both LEDs (ButtonFeedback).

#include <cstdint>

namespace board_ui {

// ---------------------------------------------------------------- LEDs ----

// LED patterns are indexed by the LED task's loop count, not by wall-clock
// time: a pattern computed from `time mod period` aliases when the loop runs
// late (a 200 ms loop samples a 200 ms blink at the same phase every pass and
// it reads as solid — seen in Wokwi). Counting ticks keeps every blink a
// blink; a starved task just blinks slower. Timings below assume kTickMs.
constexpr std::int64_t kTickMs = 50;

// What the firmware knows, sampled by the LED task.
struct Health {
    bool flarm_data = false;  // NMEA from the FLARM seen in the last few seconds
    bool session    = false;  // a FLARM download session holds the UART (no NMEA then)
    bool busy       = false;  // firmware update in progress
    bool client     = false;  // a phone or tablet is connected (WiFi or BLE)
};

// Red LED.
enum class StatusPattern : std::uint8_t {
    Off,      // nothing wrong
    NoFlarm,  // 500 ms on / 500 ms off — no data from the FLARM
    Fault,    // three short blips every 2 s — charge-port fault
};

// Green LED.
enum class GreenPattern : std::uint8_t {
    Waiting,    // 1 s on / 1 s off — running, no device connected
    Connected,  // solid — a device is connected
    Busy,       // 50 ms on / 50 ms off — download or update, do not switch off
};

// A Classic FLARM on the same switch needs up to about a minute before it
// sends NMEA (bench 2026-11-11: 32 to 55 s after a restart), so "no FLARM
// data" is not shown before this.
constexpr std::int64_t kFlarmGraceMs = 60'000;

// "No FLARM data" comes before the charge fault: without the FLARM the pilot
// has no traffic, and the charge port recovers by itself. A download session
// is not a fault (the FLARM sends no NMEA during it).
StatusPattern status_pattern(const Health& h, bool charge_fault, std::int64_t uptime_ms);
GreenPattern  green_pattern(const Health& h);

bool status_led_level(StatusPattern p, std::uint32_t tick);
bool green_led_level(GreenPattern p, std::uint32_t tick);

// Recovery-button feedback. It takes over BOTH LEDs, so it cannot be mistaken
// for a status or a fault, and it is always at full brightness.
enum class ButtonFeedback : std::uint8_t {
    None,
    WifiHolding,  // running, held >= kShowMs: green fast blink — "keep holding"
    BootSeen,     // held at power-on: red slow blink — "seen, keep holding"
    BootRelease,  // held at power-on >= kConfirmMs: the two alternate — "release to reset"
    Done,         // both steady — the action is set (WiFi reset: it runs on release)
};

struct LedPair {
    bool status;
    bool wifi;
};

LedPair button_feedback_levels(ButtonFeedback f, std::uint32_t tick);

// LED brightness setting (NVS cfb_cfg:led_mode, portal Display card). The
// LEDs are PWM-driven (LEDC, 10-bit); "dim" is a low duty cycle.
enum class LedMode : std::uint8_t { On = 0, Dim = 1, Off = 2 };

// What an LED is showing, for the brightness rules in led_duty():
//   Normal   — green waiting / connected: follow the setting.
//   Fault    — anything the pilot must not miss (red patterns, green "busy"):
//              never dark, so Off shows it dim.
//   Feedback — recovery-button feedback: always full, because the pilot is
//              holding the button and looking for it.
enum class LedRole : std::uint8_t { Normal, Fault, Feedback };

constexpr std::uint32_t kDutyMax = 1023;  // 10-bit LEDC
constexpr std::uint32_t kDutyDim = 102;   // ~10 % on-time; tune on the PCB with POST /api/debug/led?duty=N

std::uint32_t led_duty(LedMode mode, LedRole role, bool lit);
LedRole status_led_role(StatusPattern p);
LedRole green_led_role(GreenPattern p);

// ------------------------------------------------- recovery button ----

// Power-on gesture: hold the button while powering on, keep holding for at
// least kConfirmMs, then release -> full factory reset. Releasing earlier is
// an accidental bump (normal boot). A button still held after kStuckMs is
// treated as a shorted/stuck switch and the unit boots normally — requiring
// the release is what keeps a stuck switch from reset-looping the unit.
enum class BootAction : std::uint8_t {
    Pending,      // still held, keep sampling
    NormalBoot,
    FactoryReset,
    StuckSwitch,  // boot normally, log a warning
};

class BootGesture {
public:
    static constexpr std::int64_t kConfirmMs = 5'000;
    static constexpr std::int64_t kStuckMs   = 30'000;

    // `pressed` = button level is active (low on the PCB). `t_ms` is time
    // since the first sample; call with t_ms = 0 first.
    BootAction update(bool pressed, std::int64_t t_ms);

    // True once the hold has passed kConfirmMs (LED feedback: "release now").
    bool confirmed() const { return confirmed_; }

private:
    bool         confirmed_ = false;
    BootAction   result_    = BootAction::Pending;
};

// Runtime gesture: a continuous hold of kWifiResetMs, then a release, clears
// the WiFi credentials only. The gesture does not arm until the button has
// been seen released once after boot (so a button held through the boot
// gesture, or a stuck one, never fires it), and it fires once per press.
//
// It fires on the RELEASE, not at kWifiResetMs. The reset restarts the
// bridge; firing with the button still down would start the boot gesture
// with the button held, and a pilot who kept holding a few seconds more would
// get a full factory reset on letting go.
enum class RuntimeEvent : std::uint8_t {
    None,
    Holding,    // held >= kShowMs: ButtonFeedback::WifiHolding
    Ready,      // held >= kWifiResetMs: ButtonFeedback::Done until released
    WifiReset,  // released after Ready: fire now (returned exactly once per press)
};

class RuntimeGesture {
public:
    static constexpr std::int64_t kShowMs      = 2'000;
    static constexpr std::int64_t kWifiResetMs = 10'000;

    RuntimeEvent update(bool pressed, std::int64_t t_ms);
    bool armed() const { return armed_; }

private:
    bool         armed_       = false;
    bool         holding_     = false;
    bool         ready_       = false;
    std::int64_t press_start_ = 0;
};

}  // namespace board_ui
