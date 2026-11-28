#include "charge_port/charge_port.hpp"

#include <mutex>
#include <optional>
#include <utility>

#include <driver/temperature_sensor.h>
#include <esp_adc/adc_cali.h>
#include <esp_adc/adc_cali_scheme.h>
#include <esp_adc/adc_oneshot.h>
#include <esp_log.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <sdkconfig.h>

#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG_ENABLED
#include <driver/usb_serial_jtag.h>
#endif

namespace charge_port {

namespace {

constexpr char       TAG[] = "charge_port";
constexpr TickType_t kPoll = pdMS_TO_TICKS(500);
// VBUS_SENSE divider: 100k / 100k, so the pin sees half of USB_VBUS (5.08 V
// reads ~2.54 V, inside the 12 dB range). Source impedance is 50 kOhm with
// 100 nF on the node, so a few back-to-back reads are just averaging.
constexpr float kVbusDivider = 2.0f;
constexpr int   kVbusReads   = 4;

Pins                        g_pins;
temperature_sensor_handle_t g_tsens = nullptr;
adc_oneshot_unit_handle_t   g_adc   = nullptr;
adc_cali_handle_t           g_cali  = nullptr;
adc_channel_t               g_adc_ch{};
std::mutex                  g_mu;  // guards g_ctl
std::optional<Controller>   g_ctl;
std::function<void(bool)>   g_on_alarm;

void drive_enable(bool on) {
    // Open-drain: 1 releases the line (R19 pulls EN high), 0 pulls it low.
    if (g_pins.enable != GPIO_NUM_NC) gpio_set_level(g_pins.enable, on ? 1 : 0);
}

// ADC1 only: ADC2 is unusable while WiFi runs. Without calibration the
// reading is not trustworthy enough to tell 4 V from 5 V, so a missing
// curve-fitting scheme means "no VBUS sense" (FAULT#-only fallback).
bool init_vbus(gpio_num_t pin) {
    adc_unit_t unit{};
    if (adc_oneshot_io_to_channel(pin, &unit, &g_adc_ch) != ESP_OK || unit != ADC_UNIT_1) {
        ESP_LOGW(TAG, "IO%d is not an ADC1 pin — no VBUS sense", static_cast<int>(pin));
        return false;
    }
    adc_oneshot_unit_init_cfg_t ucfg = {};
    ucfg.unit_id = unit;
    esp_err_t err = adc_oneshot_new_unit(&ucfg, &g_adc);
    adc_oneshot_chan_cfg_t ccfg = {};
    ccfg.atten    = ADC_ATTEN_DB_12;
    ccfg.bitwidth = ADC_BITWIDTH_DEFAULT;
    if (err == ESP_OK) err = adc_oneshot_config_channel(g_adc, g_adc_ch, &ccfg);
    adc_cali_curve_fitting_config_t cal = {};
    cal.unit_id  = unit;
    cal.chan     = g_adc_ch;
    cal.atten    = ADC_ATTEN_DB_12;
    cal.bitwidth = ADC_BITWIDTH_DEFAULT;
    if (err == ESP_OK) err = adc_cali_create_scheme_curve_fitting(&cal, &g_cali);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "VBUS ADC unavailable (0x%x) — FAULT#-only back-off", err);
        if (g_adc) adc_oneshot_del_unit(g_adc);
        g_adc  = nullptr;
        g_cali = nullptr;
        return false;
    }
    return true;
}

bool read_vbus(float& volts) {
    int sum_mv = 0;
    for (int i = 0; i < kVbusReads; ++i) {
        int raw = 0, mv = 0;
        if (adc_oneshot_read(g_adc, g_adc_ch, &raw) != ESP_OK) return false;
        if (adc_cali_raw_to_voltage(g_cali, raw, &mv) != ESP_OK) return false;
        sum_mv += mv;
    }
    volts = static_cast<float>(sum_mv) / kVbusReads / 1000.0f * kVbusDivider;
    return true;
}

Sample take_sample() {
    Sample s;
    s.now_ms    = esp_timer_get_time() / 1000;
    s.fault_low = g_pins.fault != GPIO_NUM_NC && gpio_get_level(g_pins.fault) == 0;
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG_ENABLED
    // The connection monitor watches for SOF frames, which only arrive while
    // SW1 is in PROG and a host is attached.
    s.usb_host = usb_serial_jtag_is_connected();
#endif
    if (g_adc) s.vbus_valid = read_vbus(s.vbus_v);
    if (g_tsens) {
        float c = 0.0f;
        s.die_valid = temperature_sensor_get_celsius(g_tsens, &c) == ESP_OK;
        s.die_c     = c;
    }
    return s;
}

void log_changes(const Status& a, const Status& b) {
    if (a.fault != b.fault) {
        if (b.fault && b.usb_host) {
            ESP_LOGI(TAG, "FAULT# low with a USB host attached (PROG mode) — expected, not alarmed");
        } else if (b.fault) {
            ESP_LOGW(TAG, "charge-port fault asserted (FAULT# low)");
        } else {
            ESP_LOGI(TAG, "charge-port fault cleared (FAULT# high)");
        }
    }
    if (a.at_limit != b.at_limit && b.at_limit) {
        ESP_LOGI(TAG, "at the current limit, VBUS %.2f V — phone charging, not a fault",
                 static_cast<double>(b.vbus_v));
    }
    if (a.no_output != b.no_output) {
        if (b.no_output) {
            ESP_LOGW(TAG, "port on but VBUS %.2f V with FAULT# high — U2 / EN line?",
                     static_cast<double>(b.vbus_v));
        } else {
            ESP_LOGI(TAG, "port voltage back (%.2f V)", static_cast<double>(b.vbus_v));
        }
    }
    if (a.thermal_shed != b.thermal_shed) {
        if (b.thermal_shed) {
            ESP_LOGW(TAG, "die %.1f C — charging paused (thermal)", static_cast<double>(b.die_c));
        } else {
            ESP_LOGI(TAG, "die %.1f C — thermal pause lifted", static_cast<double>(b.die_c));
        }
    }
    if (a.host_off != b.host_off) {
        if (b.host_off) {
            ESP_LOGI(TAG, "USB host attached (PROG) — port held off so it can't back-feed the host's VBUS");
        } else {
            ESP_LOGI(TAG, "USB host gone — port back to the normal decision");
        }
    }
    if (a.fault_backoff != b.fault_backoff) {
        if (b.fault_backoff) {
            if (b.vbus_valid) {
                ESP_LOGW(TAG, "short / overload (FAULT# low, VBUS %.2f V) — port off, retry in %lld s",
                         static_cast<double>(b.vbus_v),
                         static_cast<long long>(Limits{}.backoff_ms / 1000));
            } else {
                ESP_LOGW(TAG, "FAULT# held low — port off, retry in %lld s",
                         static_cast<long long>(Limits{}.backoff_ms / 1000));
            }
        } else {
            ESP_LOGI(TAG, "fault back-off ended — retrying the port");
        }
    }
    if (a.brownout_hold != b.brownout_hold && !b.brownout_hold) {
        ESP_LOGI(TAG, "brown-out hold ended — retrying the port");
    }
    if (a.enabled != b.enabled) {
        ESP_LOGI(TAG, "port %s", b.enabled ? "ON" : "OFF");
    }
}

void poll_task(void*) {
    bool alarm = false;
    if (g_on_alarm) g_on_alarm(alarm);
    for (;;) {
        const Sample s = take_sample();
        Status before, after;
        {
            std::lock_guard<std::mutex> lk(g_mu);
            before = g_ctl->status();
            after  = g_ctl->update(s);
            drive_enable(after.enabled);
        }
        log_changes(before, after);
        if (after.alarm() != alarm) {
            alarm = after.alarm();
            if (g_on_alarm) g_on_alarm(alarm);
        }
        vTaskDelay(kPoll);
    }
}

}  // namespace

void init(const Pins& pins, bool user_enabled) {
    g_pins = pins;
    const bool control = pins.enable != GPIO_NUM_NC;
    const bool sense   = pins.fault != GPIO_NUM_NC;
    const bool vsense  = pins.vbus != GPIO_NUM_NC && init_vbus(pins.vbus);
    // Only ESP_RST_BROWNOUT is acted on. If the rail collapses all the way
    // the chip reports a power-on reset instead, which is indistinguishable
    // from switching the glider on, so that case keeps charging.
    const bool brownout = control && esp_reset_reason() == ESP_RST_BROWNOUT;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_ctl.emplace(Board{.control = control, .fault = sense, .vbus = vsense}, user_enabled);
        if (brownout) g_ctl->hold_after_brownout(esp_timer_get_time() / 1000);
    }
    if (brownout) {
        ESP_LOGW(TAG, "restarted from a brown-out — port held off for %lld s (supply too weak?)",
                 static_cast<long long>(Limits{}.brownout_hold_ms / 1000));
    }

    if (sense) {
        gpio_config_t cfg = {};
        cfg.pin_bit_mask = 1ULL << pins.fault;
        cfg.mode         = GPIO_MODE_INPUT;
        // External 10k pull-up (R5); the internal one keeps the pin idle
        // high (= OK) if that resistor is ever missing.
        cfg.pull_up_en   = GPIO_PULLUP_ENABLE;
        ESP_ERROR_CHECK(gpio_config(&cfg));
    }

    if (control) {
        // Latch "released" before enabling the open-drain driver so the
        // switch to output can't glitch EN low.
        gpio_set_level(pins.enable, 1);
        gpio_config_t cfg = {};
        cfg.pin_bit_mask = 1ULL << pins.enable;
        cfg.mode         = GPIO_MODE_OUTPUT_OD;
        // R19 is the real pull-up; the internal one is a backstop.
        cfg.pull_up_en   = GPIO_PULLUP_ENABLE;
        ESP_ERROR_CHECK(gpio_config(&cfg));
        drive_enable(status().enabled);
    }

    // 20..100 °C picks the sensor's ±2 °C range, which covers both
    // thresholds. Failure only costs thermal shedding (the controller fails
    // open), so it is logged, not fatal.
    const temperature_sensor_config_t tcfg = TEMPERATURE_SENSOR_CONFIG_DEFAULT(20, 100);
    esp_err_t err = temperature_sensor_install(&tcfg, &g_tsens);
    if (err == ESP_OK) err = temperature_sensor_enable(g_tsens);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "temperature sensor unavailable (0x%x) — no thermal shedding", err);
        if (g_tsens) temperature_sensor_uninstall(g_tsens);
        g_tsens = nullptr;
    }

    ESP_LOGI(TAG, "init: control=%s fault=%s vbus=%s user=%s",
             control ? "yes" : "no", sense ? "yes" : "no", vsense ? "yes" : "no",
             user_enabled ? "on" : "off");
}

void start(std::function<void(bool alarm)> on_alarm) {
    g_on_alarm = std::move(on_alarm);
    xTaskCreate(&poll_task, "charge_port", 3072, nullptr, 3, nullptr);
}

void set_user_enabled(bool on) {
    std::lock_guard<std::mutex> lk(g_mu);
    if (!g_ctl) return;
    g_ctl->set_user_enabled(on);
    drive_enable(g_ctl->status().enabled);
    ESP_LOGI(TAG, "user setting: %s (port %s)", on ? "on" : "off",
             g_ctl->status().enabled ? "ON" : "OFF");
}

Status status() {
    std::lock_guard<std::mutex> lk(g_mu);
    return g_ctl ? g_ctl->status() : Status{};
}

}  // namespace charge_port
