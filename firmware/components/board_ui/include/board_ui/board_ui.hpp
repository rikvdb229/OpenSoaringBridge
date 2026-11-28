#pragma once

// Red (status) LED, green (WiFi) LED and recovery button driver. What the
// LEDs mean is in logic.hpp. Pin assignments come from app_main per PCB
// revision; a pin set to GPIO_NUM_NC is simply not driven, so older boards
// (one status LED, no button) use the same code path.

#include <functional>

#include <driver/gpio.h>

#include "board_ui/logic.hpp"

namespace board_ui {

struct Pins {
    gpio_num_t status_led   = GPIO_NUM_NC;  // active-high
    gpio_num_t wifi_led     = GPIO_NUM_NC;  // active-high
    gpio_num_t recovery_btn = GPIO_NUM_NC;  // active-low, external pull-up
};

// Configure the GPIOs. Call once, early in app_main.
void init(const Pins& pins);

// Power-on recovery gesture (see BootGesture). Returns immediately with
// NormalBoot when the button is absent or not pressed; otherwise blocks while
// it is held (at most BootGesture::kStuckMs), driving both LEDs as feedback.
// The caller performs the reset for FactoryReset.
BootAction run_boot_gesture();

// Spawn the LED / button task. `on_wifi_reset` runs on the board_ui task
// when the button is released after a full hold, once both LEDs have shown
// "done" for 1 s (it is expected to clear credentials and restart).
void start(std::function<void()> on_wifi_reset);

// Where the LED task reads the bridge's health from, every 500 ms. A plain
// function pointer (a captureless lambda), so it can be set from app_main
// once the objects it reads exist, while the task is already running. Until
// it is set the LEDs show "running, waiting, nothing wrong".
void set_health_source(Health (*fn)());

// Charge-port fault indication on the red LED.
void set_fault(bool fault);

// Firmware update in progress: green flickers ("do not switch off"). Counted,
// so nested or overlapping updates are safe.
void set_busy(bool busy);
struct BusyGuard {
    BusyGuard() { set_busy(true); }
    ~BusyGuard() { set_busy(false); }
    BusyGuard(const BusyGuard&)            = delete;
    BusyGuard& operator=(const BusyGuard&) = delete;
};

// LED brightness (On / Dim / Off), applied on the next 50 ms tick. Rules in
// led_duty(): button feedback stays full, a fault is never dark. Persisted by
// the caller (config_store led_mode).
void    set_led_mode(LedMode m);
LedMode led_mode();
// Bench brightness preview (POST /api/debug/led), for tuning kDutyDim on a
// board: both LEDs steady at `duty` (0..kDutyMax); -1 returns to normal.
// RAM only, never saved.
void    set_led_preview(int duty);

}  // namespace board_ui
