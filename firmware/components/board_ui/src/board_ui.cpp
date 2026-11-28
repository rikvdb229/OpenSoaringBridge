#include "board_ui/board_ui.hpp"

#include <atomic>
#include <utility>

#include <driver/ledc.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace board_ui {

namespace {

constexpr char TAG[] = "board_ui";

// 50 ms keeps the fast button-feedback blink crisp; the button's RC (10k /
// 100 nF = 1 ms) needs no further debouncing at this rate.
constexpr TickType_t kTick = pdMS_TO_TICKS(kTickMs);
// The health source takes the telemetry mutex and asks the WiFi driver for
// its station list; 500 ms is plenty for an LED.
constexpr std::uint32_t kHealthPollTicks = 10;

// Both LEDs run on LEDC so they can be dimmed (LedMode::Dim). 5 kHz is far
// above visible flicker; 10-bit matches kDutyMax.
constexpr ledc_mode_t      kLedcMode  = LEDC_LOW_SPEED_MODE;
constexpr ledc_timer_t     kLedcTimer = LEDC_TIMER_0;
constexpr ledc_channel_t   kChStatus  = LEDC_CHANNEL_0;
constexpr ledc_channel_t   kChWifi    = LEDC_CHANNEL_1;
constexpr std::uint32_t    kLedcHz    = 5000;

Pins                              g_pins;
std::atomic<bool>                 g_fault{false};
std::atomic<std::uint8_t>         g_mode{static_cast<std::uint8_t>(LedMode::On)};
std::atomic<int>                  g_preview{-1};    // bench brightness preview, -1 = off
bool                              g_ledc = false;   // false: plain GPIO fallback
std::atomic<Health (*)()>         g_health_fn{nullptr};
std::atomic<int>                  g_busy{0};
std::function<void()>             g_on_wifi_reset;

inline std::int64_t now_ms() { return esp_timer_get_time() / 1000; }

// Drive one LED at `duty` (0..kDutyMax). Skips the LEDC write when the duty
// has not changed, so the 50 ms loop costs nothing in steady state.
void set_duty(gpio_num_t pin, ledc_channel_t ch, std::uint32_t duty, std::uint32_t& last) {
    if (pin == GPIO_NUM_NC || duty == last) return;
    last = duty;
    if (g_ledc) {
        ledc_set_duty(kLedcMode, ch, duty);
        ledc_update_duty(kLedcMode, ch);
    } else {
        gpio_set_level(pin, duty > 0 ? 1 : 0);
    }
}

std::uint32_t g_last_status = UINT32_MAX;
std::uint32_t g_last_wifi   = UINT32_MAX;

void set_status(std::uint32_t duty) { set_duty(g_pins.status_led, kChStatus, duty, g_last_status); }
void set_wifi(std::uint32_t duty)   { set_duty(g_pins.wifi_led,   kChWifi,   duty, g_last_wifi); }

LedMode mode() { return static_cast<LedMode>(g_mode.load(std::memory_order_relaxed)); }

bool button_pressed() {
    return g_pins.recovery_btn != GPIO_NUM_NC && gpio_get_level(g_pins.recovery_btn) == 0;
}

// Button feedback: both LEDs, always at full brightness.
void show_feedback(ButtonFeedback f, std::uint32_t tick) {
    const LedPair lv = button_feedback_levels(f, tick);
    set_status(lv.status ? kDutyMax : 0);
    set_wifi(lv.wifi ? kDutyMax : 0);
}

void ui_task(void*) {
    RuntimeGesture gesture;
    Health         health;
    bool           have_health = false;
    std::uint32_t  tick = 0;
    for (;; ++tick) {
        const std::int64_t t = now_ms();
        if (g_pins.recovery_btn != GPIO_NUM_NC) {
            const RuntimeEvent ev = gesture.update(button_pressed(), t);
            if (ev == RuntimeEvent::WifiReset) {
                ESP_LOGW(TAG, "recovery button held %lld ms and released — clearing WiFi credentials",
                         static_cast<long long>(RuntimeGesture::kWifiResetMs));
                show_feedback(ButtonFeedback::Done, tick);
                vTaskDelay(pdMS_TO_TICKS(1'000));
                if (g_on_wifi_reset) g_on_wifi_reset();
                continue;
            }
            // Button feedback owns both LEDs, ahead of the preview and the status.
            if (ev == RuntimeEvent::Holding || ev == RuntimeEvent::Ready) {
                show_feedback(ev == RuntimeEvent::Ready ? ButtonFeedback::Done
                                                        : ButtonFeedback::WifiHolding, tick);
                vTaskDelay(kTick);
                continue;
            }
        }
        if (const int pv = g_preview.load(std::memory_order_relaxed); pv >= 0) {
            set_status(static_cast<std::uint32_t>(pv));
            set_wifi(static_cast<std::uint32_t>(pv));
            vTaskDelay(kTick);
            continue;
        }
        if (tick % kHealthPollTicks == 0) {
            if (auto* fn = g_health_fn.load(std::memory_order_relaxed)) {
                health      = fn();
                have_health = true;
            }
        }
        Health h = health;
        h.busy = h.busy || g_busy.load(std::memory_order_relaxed) > 0;
        // No source yet (early boot): nothing is known to be wrong.
        const StatusPattern red = have_health
            ? status_pattern(h, g_fault.load(std::memory_order_relaxed), t)
            : (g_fault.load(std::memory_order_relaxed) ? StatusPattern::Fault : StatusPattern::Off);
        const GreenPattern green = green_pattern(h);
        const LedMode m = mode();
        set_status(led_duty(m, status_led_role(red), status_led_level(red, tick)));
        set_wifi(led_duty(m, green_led_role(green), green_led_level(green, tick)));
        vTaskDelay(kTick);
    }
}

bool init_ledc(const Pins& pins) {
    ledc_timer_config_t tc = {};
    tc.speed_mode      = kLedcMode;
    tc.duty_resolution = LEDC_TIMER_10_BIT;
    tc.timer_num       = kLedcTimer;
    tc.freq_hz         = kLedcHz;
    tc.clk_cfg         = LEDC_AUTO_CLK;
    if (ledc_timer_config(&tc) != ESP_OK) return false;
    for (auto [pin, ch] : {std::pair{pins.status_led, kChStatus}, std::pair{pins.wifi_led, kChWifi}}) {
        if (pin == GPIO_NUM_NC) continue;
        ledc_channel_config_t cc = {};
        cc.gpio_num   = pin;
        cc.speed_mode = kLedcMode;
        cc.channel    = ch;
        cc.timer_sel  = kLedcTimer;
        cc.duty       = 0;
        cc.hpoint     = 0;
        if (ledc_channel_config(&cc) != ESP_OK) return false;
    }
    return true;
}

}  // namespace

void init(const Pins& pins) {
    g_pins = pins;
    g_ledc = init_ledc(pins);
    if (!g_ledc) {
        // LEDC unavailable: plain GPIO, on/off only (Dim reads as On).
        ESP_LOGW(TAG, "LEDC init failed — LEDs on plain GPIO, no dimming");
        std::uint64_t out_mask = 0;
        if (pins.status_led != GPIO_NUM_NC) out_mask |= 1ULL << pins.status_led;
        if (pins.wifi_led != GPIO_NUM_NC)   out_mask |= 1ULL << pins.wifi_led;
        if (out_mask) {
            gpio_config_t cfg = {};
            cfg.pin_bit_mask = out_mask;
            cfg.mode         = GPIO_MODE_OUTPUT;
            ESP_ERROR_CHECK(gpio_config(&cfg));
        }
    }
    set_status(0);
    set_wifi(0);
    if (pins.recovery_btn != GPIO_NUM_NC) {
        gpio_config_t cfg = {};
        cfg.pin_bit_mask = 1ULL << pins.recovery_btn;
        cfg.mode         = GPIO_MODE_INPUT;
        // External 10k pull-up on the PCB; the internal one keeps the pin
        // idle-high if that resistor is ever missing.
        cfg.pull_up_en   = GPIO_PULLUP_ENABLE;
        ESP_ERROR_CHECK(gpio_config(&cfg));
    }
}

BootAction run_boot_gesture() {
    if (!button_pressed()) return BootAction::NormalBoot;

    ESP_LOGW(TAG, "recovery button held at power-on — hold %lld s and release for factory reset",
             static_cast<long long>(BootGesture::kConfirmMs / 1000));
    BootGesture gesture;
    const std::int64_t t0 = now_ms();
    BootAction action = BootAction::Pending;
    for (std::uint32_t tick = 0; action == BootAction::Pending; ++tick) {
        action = gesture.update(button_pressed(), now_ms() - t0);
        // Red slow blink while counting ("seen, keep holding"), the two LEDs
        // taking turns once a release would reset.
        show_feedback(gesture.confirmed() ? ButtonFeedback::BootRelease : ButtonFeedback::BootSeen, tick);
        vTaskDelay(kTick);
    }
    switch (action) {
        case BootAction::FactoryReset:
            ESP_LOGW(TAG, "boot gesture: factory reset requested");
            show_feedback(ButtonFeedback::Done, 0);
            vTaskDelay(pdMS_TO_TICKS(1'000));
            break;
        case BootAction::StuckSwitch:
            ESP_LOGW(TAG, "recovery button low for %lld s at boot — stuck switch? booting normally",
                     static_cast<long long>(BootGesture::kStuckMs / 1000));
            break;
        default:
            ESP_LOGI(TAG, "boot gesture: released early — normal boot");
            break;
    }
    set_status(0);
    set_wifi(0);
    return action;
}

void start(std::function<void()> on_wifi_reset) {
    g_on_wifi_reset = std::move(on_wifi_reset);
    xTaskCreate(&ui_task, "board_ui", 3072, nullptr, 3, nullptr);
}

void set_health_source(Health (*fn)()) { g_health_fn.store(fn, std::memory_order_relaxed); }

void set_fault(bool fault) { g_fault.store(fault, std::memory_order_relaxed); }

void set_busy(bool busy) { g_busy.fetch_add(busy ? 1 : -1, std::memory_order_relaxed); }

void set_led_mode(LedMode m) { g_mode.store(static_cast<std::uint8_t>(m), std::memory_order_relaxed); }
LedMode led_mode() { return mode(); }

void set_led_preview(int duty) {
    g_preview.store(duty > static_cast<int>(kDutyMax) ? static_cast<int>(kDutyMax) : duty,
                    std::memory_order_relaxed);
}

}  // namespace board_ui
