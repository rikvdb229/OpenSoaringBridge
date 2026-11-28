#pragma once

// USB-A phone-charge port driver: polls FAULT#, the port voltage, the ESP32-S3
// die temperature and the USB-Serial-JTAG host state every 500 ms, runs
// charge_port::Controller and drives the EN line. Pin assignments come from app_main per PCB revision;
// a pin set to GPIO_NUM_NC is not touched, so older boards (no EN, no FAULT#,
// no VBUS sense) use the same code path and just report less.
//
// EN is driven open-drain and never actively high. "On" releases the pin, so
// R19 pulls EN up; "off" pulls it low. Reset, a panic reboot or firmware that
// never calls init() therefore all leave the port on.

#include <functional>

#include <driver/gpio.h>

#include "charge_port/logic.hpp"

namespace charge_port {

struct Pins {
    gpio_num_t fault  = GPIO_NUM_NC;  // FAULT#: active-low, external pull-up (V3.1+: IO38)
    gpio_num_t enable = GPIO_NUM_NC;  // CHG_EN: active-high, R19 pull-up (V3.2 rev d: IO40)
    // VBUS_SENSE: an ADC1 pin on USB_VBUS through a 100k/100k divider
    // (V3.2 rev d: IO2 = ADC1_CH1).
    gpio_num_t vbus   = GPIO_NUM_NC;
};

// Configure the pins and the temperature sensor and apply the persisted user
// setting. Call once, after config_store::init().
void init(const Pins& pins, bool user_enabled);

// Spawn the poll task. `on_alarm` runs on that task each time
// Status::alarm() changes (and once at start-up if it is already set).
void start(std::function<void(bool alarm)> on_alarm);

// Apply the user setting live. Persisting it is the caller's job
// (config_store::PendingConfig::charge_enabled).
void set_user_enabled(bool on);

// Copy of the latest status. Safe from any task; before init() it reports
// the hardware default (port on, no control).
Status status();

}  // namespace charge_port
