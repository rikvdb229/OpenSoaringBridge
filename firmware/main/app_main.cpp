// ClassicFlarmBridge — Phase 4 wiring.
// Dual-UART passthrough (P2) + WiFi AP + TCP NMEA broadcast (P3) +
// on-demand bincom session (P4). Boot-time FLARM recovery runs before
// routing. FLARM NMEA lines are assembled with checksum validation and
// fanned out to the instrument UART and every connected TCP client on
// port 2000. A debug smoke task runs `list_flights` 30 s after boot so
// the end-to-end bincom + session handoff path is exercised each boot.

#include <algorithm>
#include <array>
#include <cstring>
#include <driver/gpio.h>
#include <esp_coexist.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_mac.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_system.h>
#include <esp_task_wdt.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "ble_nmea/server.hpp"
#include "board_ui/board_ui.hpp"
#include "charge_port/charge_port.hpp"
#include "captive_portal/captive_portal.hpp"
#include "config_store/config_store.hpp"
#include "firmware_ota/firmware_ota.hpp"
#include "http_api/server.hpp"
#include "nmea/checksum.hpp"
#include "pilot_store/pilot_store.hpp"
#include "port_config/app_link.hpp"
#include "port_config/port_config.hpp"
#include "rf_test/rf_test.hpp"
#include "rmb_arbiter/arbiter.hpp"
#include "sd_store/sd_store.hpp"
#include "task_store/task_store.hpp"
#include "wp_store/wp_store.hpp"
#include "telemetry/live_state.hpp"
#include "telemetry/nav.hpp"
#include "telemetry/parsers.hpp"
#include "ws_server/server.hpp"
#include "router/autobaud.hpp"
#include "router/boot_recovery.hpp"
#include "router/router.hpp"
#include "session_manager/manager.hpp"
#include "tcp_nmea/server.hpp"
#include "uart_bus/bus.hpp"
#include "wifi_ap/ap.hpp"

namespace {

constexpr char TAG[]          = "cfb";

// A new image below this at its 30 s check is rolled back. Idle is about 60 KB.
constexpr unsigned kOtaMinInternalRam = 24 * 1024;

// FLARM is on UART1 / IO9-IO10 in every PCB revision.
constexpr uart_port_t FLARM_UART = UART_NUM_1;
constexpr gpio_num_t FLARM_TX    = GPIO_NUM_10;
constexpr gpio_num_t FLARM_RX    = GPIO_NUM_9;
constexpr int        FLARM_BAUD  = 19200;

// V3 (OpenSoaringBridge, 3-port). The single V1 instrument port is carried on
// INSTR1 = UART0 rebound via the GPIO matrix to TX=IO14 / RX=IO13 (driven by
// U8 -> P2 left), making the UART0 rebind the load-bearing instrument path.
// INSTR2 = UART2 at IO11/IO12 (U7 ch2 -> P3 right). The nav emitter fans
// $GPRMB out to both INSTR1 and INSTR2 per each port's role + forward_waypoint
// (see emit_to_taps); INSTR2 stays silent until configured role=instrument_in.
// Status LED relocated IO14 -> IO48 to free IO14 for INSTR1_TX. Console is on
// native USB-Serial-JTAG (sdkconfig.defaults), so UART0 is free for app use.
#if CONFIG_CFB_PCB_V3_2
// V3.2: status LED IO48 -> IO21, WiFi LED on IO47, recovery button on IO48
// (active-low, 10k pull-up + 100 nF). See board_ui for the gestures.
constexpr gpio_num_t  LED_PIN      = GPIO_NUM_21;
constexpr gpio_num_t  WIFI_LED_PIN = GPIO_NUM_47;
constexpr gpio_num_t  RECOVERY_PIN = GPIO_NUM_48;
// V3.2 rev d: CHG_EN (IO40, MTDO pad, free while JTAG stays on
// USB-Serial-JTAG) -> U2 AP22653 EN, active-high with R19 10k pull-up. See
// charge_port for the open-drain drive and the shedding policy.
constexpr gpio_num_t  CHARGE_EN_PIN = GPIO_NUM_40;
// V3.2 rev d: VBUS_SENSE (IO2 = ADC1_CH1) = USB_VBUS through 100k/100k +
// 100 nF. Tells a phone at the current limit (VBUS up) from a short (VBUS down).
constexpr gpio_num_t  VBUS_SENSE_PIN = GPIO_NUM_2;
#else
constexpr gpio_num_t  LED_PIN      = GPIO_NUM_48;
constexpr gpio_num_t  WIFI_LED_PIN = GPIO_NUM_NC;
constexpr gpio_num_t  RECOVERY_PIN = GPIO_NUM_NC;
constexpr gpio_num_t  CHARGE_EN_PIN = GPIO_NUM_NC;  // V3.1: EN hardwired to +5V
constexpr gpio_num_t  VBUS_SENSE_PIN = GPIO_NUM_NC;
#endif
// V3.1 charge-port fault: AP22653 FAULT (active-low, open-drain, external
// 10k pull-up to +3V3) lands on IO38. High = OK, low = fault — see
// docs/plans/2026-06-14-charge-port-ap22653-rework.md.
constexpr gpio_num_t  CHARGE_FAULT_PIN = GPIO_NUM_38;
constexpr uart_port_t INSTR_UART  = UART_NUM_0;
constexpr gpio_num_t  INSTR_TX    = GPIO_NUM_14;
constexpr gpio_num_t  INSTR_RX    = GPIO_NUM_13;
constexpr int         INSTR_BAUD  = 4800;
constexpr uart_port_t INSTR2_UART = UART_NUM_2;
constexpr gpio_num_t  INSTR2_TX   = GPIO_NUM_11;
constexpr gpio_num_t  INSTR2_RX   = GPIO_NUM_12;
constexpr int         INSTR2_BAUD = 4800;

// TCP listener ports are now per-port config (port_config::default_tcp_port /
// the Ports-tab tcp_port field): FLARM 2000, INSTR1 8880, INSTR2 8881 — see
// the resolve_tcp() boot lambda below.


// Nav emitter: every 1 s, consult the rmb_arbiter and emit whichever
// $GPRMB sentence it picks (bridge-computed, TCP client, or BLE write).
// Writes to the instrument UART (LX160) + BLE NMEA stream. The bridge-
// computed sentence goes through the framing path (add checksum + CRLF);
// external sentences are emitted verbatim with their original checksum.
// A single instrument output tap: the UART bus to write and the port_config
// index that governs whether this tap forwards the $GPRMB (role + flag).
struct InstrTap {
    uart_bus::UartBus* bus;
    std::uint8_t       cfg_index;  // index into port_config::PortArray
};

struct NavEmitterCtx {
    telemetry::Telemetry*    tel;
    rmb_arbiter::Arbiter*    arb;
    router::Router*          router;  // for mark_instr_tx echo-filter notifications
    std::array<InstrTap, 2>  taps;
    std::uint8_t             n_taps;
};

void emit_framed_line(uart_bus::UartBus& instr, std::string_view framed_line) {
    // The waypoint line is essential: it may use the port's whole send budget.
    // write_line never waits, so a slow instrument cannot stall this task.
    instr.write_line(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(framed_line.data()),
        framed_line.size()), /*essential=*/true);
    // BLE push_nmea_line re-frames, so strip the trailing *CS\r\n if present
    // — feed the body (leading '$', no checksum tail).
    std::string_view body = framed_line;
    if (!body.empty() && body.back() == '\n') body.remove_suffix(1);
    if (!body.empty() && body.back() == '\r') body.remove_suffix(1);
    const auto star = body.rfind('*');
    if (star != std::string_view::npos) body = body.substr(0, star);
    if (!body.empty()) ble_nmea::push_nmea_line(body);
}

// Fan the selected $GPRMB out to every instrument tap whose live port_config
// has role=InstrumentIn AND forward_waypoint=true. The role+flag are read off a
// single port_config::snapshot() so a concurrent POST /api/config can't tear a
// read mid-loop. mark_instr_tx is content/echo-filter related, so it's called
// once per sentence (if anything went out), not once per port.
void emit_to_taps(NavEmitterCtx* ctx, std::string_view sv) {
    const auto snap = port_config::snapshot();
    for (std::uint8_t i = 0; i < ctx->n_taps; ++i) {
        const auto& cfg = snap[ctx->taps[i].cfg_index];
        if (cfg.role == static_cast<std::uint8_t>(port_config::Role::InstrumentIn)
                && cfg.forward_waypoint) {
            emit_framed_line(*ctx->taps[i].bus, sv);
            // Per-port echo-slot mark + monitor TX lane (cfg_index 1=INSTR1,
            // 2=INSTR2). V3β.2: INSTR2 needs its own echo mark so instr2_rx_task
            // drops the LX-style loopback of this $GPRMB.
            if (ctx->router) ctx->router->note_instr_tx(ctx->taps[i].cfg_index, sv);
        }
    }
}

void nav_emitter_task(void* arg) {
    auto* ctx = static_cast<NavEmitterCtx*>(arg);
    // Wait for the system to settle so our first emission doesn't race with
    // recovery chatter on UART2.
    vTaskDelay(pdMS_TO_TICKS(5000));
    esp_task_wdt_add(nullptr);
    while (true) {
        esp_task_wdt_reset();
        // Refresh the bridge-computed $GPRMB every tick so the arbiter
        // always has something to fall back to if external sources go
        // quiet. Silent when the pilot hasn't set a target or there's no fix.
        const auto target = telemetry::get_target();
        std::string bridge_body = telemetry::build_gprmb(
            telemetry::drop_stale_fix(ctx->tel->state(), esp_timer_get_time()),
            target, /*force_void=*/target.active);
        if (!bridge_body.empty()) {
            ctx->arb->submit(rmb_arbiter::Source::Bridge, bridge_body,
                             /*has_checksum=*/false, esp_timer_get_time());
        }

        const auto pick = ctx->arb->pick(esp_timer_get_time());
        if (pick.source != rmb_arbiter::Source::None) {
            if (pick.has_checksum) {
                // External sentence already has *CS — emit verbatim with
                // a CRLF terminator the originator may or may not have
                // included.
                char framed[200];
                const int n = std::snprintf(framed, sizeof(framed),
                                            "%s\r\n", pick.line.c_str());
                if (n > 0 && static_cast<std::size_t>(n) < sizeof(framed)) {
                    const std::string_view sv(framed, static_cast<std::size_t>(n));
                    emit_to_taps(ctx, sv);
                }
            } else {
                // Bridge-computed body — add checksum.
                std::string_view inner(pick.line.data() + 1, pick.line.size() - 1);
                const std::uint8_t cs = nmea::checksum(inner);
                char framed[192];
                const int n = std::snprintf(framed, sizeof(framed), "%s*%02X\r\n",
                                            pick.line.c_str(), cs);
                if (n > 0 && static_cast<std::size_t>(n) < sizeof(framed)) {
                    const std::string_view sv(framed, static_cast<std::size_t>(n));
                    emit_to_taps(ctx, sv);
                }
            }
        }
        // Wait for either an external $GPRMB to arrive (woken by
        // submit_external_gprmb) or the fallback tick, so the
        // bridge-computed $GPRMB still goes out at 1 Hz when nothing
        // external is feeding the arbiter.
        //
        // While an app supplies the waypoint, its own sentences drive the
        // timing: each arrival is sent on at once. An app sends about once a
        // second, a little slower than our tick, so a 1 s tick fired just
        // before each arrival and repeated the previous sentence (bench
        // 2026-11-22: 10 lines in 7 s on a 4800 baud wire). The longer tick
        // only repeats the last sentence when the app skips a beat.
        const bool from_app = pick.source != rmb_arbiter::Source::None
                           && pick.source != rmb_arbiter::Source::Bridge;
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(from_app ? 1500 : 1000));
    }
}

// Shared arbiter — inbound TCP + BLE callbacks push $GPRMB into it, nav
// emitter picks + emits. Exposed via global pointer set up in app_main so
// the HTTP API can expose source + override state on /api/status.
rmb_arbiter::Arbiter* g_arbiter = nullptr;

// Handle of nav_emitter_task, set after xTaskCreate. submit_external_gprmb
// notifies it on every external $GPRMB arrival so it emits immediately
// instead of waiting for its 1-Hz fallback tick. Cuts perceived "Goto"
// latency from up to 1 s + UART2 frame time down to ~250 ms total.
TaskHandle_t g_nav_emitter_handle = nullptr;

// Shared router — needed by the inbound dispatcher to write-through PFLAC
// onto UART1 (FLARM) and to mark UART2 TXs for the echo filter. Set after
// Router construction so the lambdas captured by tcp_server / ble_nmea pick
// it up the first time inbound bytes arrive.
router::Router* g_router = nullptr;

// Shared instrument UART — same reason as g_router. Direct access is fine;
// LX-bound writes don't need serialisation because nav_emitter and the
// dispatcher are both at task priority (no IRQ), and the UART driver
// itself has an internal mutex.
uart_bus::UartBus* g_instr_bus = nullptr;

// Submit a $GPRMB line from an external source (TCP / BLE). Filters out
// non-RMB sentences cheaply before the full parse + arbiter submit.
void submit_external_gprmb(rmb_arbiter::Source src, std::string_view line) {
    if (!g_arbiter) return;
    if (line.size() < 7) return;
    // "$GPRMB" / "$GNRMB" etc — require RMB as the 3-letter sentence id.
    if (line[0] != '$') return;
    if (line.size() < 7 || line.substr(3, 3) != "RMB") return;
    const auto f = telemetry::parse_gprmb(line);
    if (!f) return;  // malformed
    // Accept both A (active) and V (void) sentences — arbiter still records
    // presence, and the pilot may value knowing a client is connected even
    // if it hasn't locked a waypoint yet. Void lines still carry a valid id.
    g_arbiter->submit(src, line, /*has_checksum=*/true, esp_timer_get_time());
    // Diagnostic — temporary while chasing waypoint-change latency 2026-04-26.
    // Confirms whether XCSoar/LK8000 is actually emitting GPRMB on the port we
    // expect. If this never logs during a Goto, no external GPRMB is arriving
    // and the 10 s perceived delay is on the XCSoar side, not the bridge.
    ESP_LOGI(TAG, "arb: external RMB from %s: %.*s",
             rmb_arbiter::source_name(src),
             static_cast<int>(std::min<size_t>(line.size(), 80)), line.data());
    // Wake the emitter so the new GPRMB goes out on UART2 within milliseconds
    // instead of waiting up to 1 s for the next periodic tick.
    if (g_nav_emitter_handle) xTaskNotifyGive(g_nav_emitter_handle);
}

// Two-port architecture (2026-04-26): port determines destination, no
// sentence-type classification. Each per-port router handles one shape:
//
//   - RMB (any "$??RMB" prefix) → arbiter, tagged with the source port so
//     /api/status surfaces which port is supplying the live nav target.
//   - Anything else → forward to that port's UART verbatim.
//
// "Permissive" by design — sending $PFLX2 to :2000 (FLARM port) writes it to
// UART1; FLARM ignores foreign sentences cleanly. Strict per-port allow-lists
// would be easier to break than to help. If we ever need them, add a small
// prefix filter inside each router.
//
// Bincom on :2000 is handled inside TcpClient (non-`$` first byte); :4000
// has no SessionManager so non-`$` bytes there are silently dropped.
//
// BLE inbound is treated as FLARM-port equivalent — phone clients
// overwhelmingly target the FLARM (PFLAC writes, declaration); LX-targeted
// writes from BLE clients are essentially never seen in the wild.

bool is_rmb_line(std::string_view line) {
    return line.size() >= 7 && line[0] == '$' && line.substr(3, 3) == "RMB";
}

// In flight an app may only query the FLARM; see port_config/app_link.hpp.
bool app_line_allowed(std::string_view line, const char* via) {
    if (port_config::app_may_send_to_flarm(line, port_config::airborne())) return true;
    ESP_LOGW(TAG, "in flight: refused an app's %.*s from %s",
             static_cast<int>(std::min<std::size_t>(line.size(), 16)), line.data(), via);
    return false;
}

void route_flarm_port_line(std::string_view line) {
    if (is_rmb_line(line)) {
        submit_external_gprmb(rmb_arbiter::Source::TcpFlarm, line);
        return;
    }
    if (!app_line_allowed(line, "TCP")) return;
    if (g_router) g_router->forward_to_flarm(line);
}

// False when the port (1 = INSTR1, 2 = INSTR2) only sends: an app's sentences
// must not reach its wire. See port_config::accepts_app_input().
bool port_takes_app_input(std::size_t idx) {
    const auto snap = port_config::snapshot();
    return port_config::accepts_app_input(
        static_cast<port_config::Role>(snap[idx].role));
}

void route_lx_port_line(std::string_view line) {
    if (!port_takes_app_input(1)) return;
    if (is_rmb_line(line)) {
        submit_external_gprmb(rmb_arbiter::Source::TcpLx, line);
        return;
    }
    if (g_router) g_router->forward_to_instr(line);
}

void route_instr2_port_line(std::string_view line) {
    // Scope A: INSTR2 is not a nav source — inbound lines are a raw passthrough
    // to the INSTR2 device (symmetric with its RX surfacing on the same port),
    // NOT submitted to the $GPRMB arbiter.
    if (!port_takes_app_input(2)) return;
    if (g_router) g_router->forward_to_instr2(line);
}

void route_ble_inbound_line(std::string_view line) {
    // BLE clients target the FLARM by convention. RMB still goes to the
    // arbiter, tagged Ble so /api/status can show "BLE supplied the GPRMB".
    if (is_rmb_line(line)) {
        submit_external_gprmb(rmb_arbiter::Source::Ble, line);
        return;
    }
    if (!app_line_allowed(line, "Bluetooth")) return;
    if (g_router) g_router->forward_to_flarm(line);
}

}  // namespace

extern "C" void app_main(void) {
    // Hold the three MAX3232 transmitter inputs at idle (high) until the UART
    // buses take the pins over below, after the recovery-button gesture
    // (up to 30 s). They have no pull of their own and float at reset. The
    // bootloader hook (bootloader_components/cfb_boot_hooks) already did this;
    // repeating it covers boards whose bootloader predates the hook, since
    // OTA never updates the bootloader. The UART TX driver overrides the weak
    // pull-up, so it can stay on.
    for (const gpio_num_t tx : std::array{FLARM_TX, INSTR_TX, INSTR2_TX}) {
        gpio_pullup_en(tx);
    }
    ESP_LOGI(TAG, "ClassicFlarmBridge firmware starting (Phase 4: bincom session + all prior)");

    // NimBLE emits one "GATT procedure initiated: notify; att_handle=N" block
    // per BLE notify, so a sustained NMEA stream floods the serial monitor at
    // INFO level (~30 lines/s of pure ceremony). Bump it to WARN so monitor
    // sessions stay readable; we still see real BLE faults.
    esp_log_level_set("NimBLE", ESP_LOG_WARN);

    board_ui::init({
        .status_led   = LED_PIN,
        .wifi_led     = WIFI_LED_PIN,
        .recovery_btn = RECOVERY_PIN,
    });

    // The flight-critical loops (UART readers, nav emitter) register themselves
    // and a hang reboots the bridge. Idle tasks are left out: a busy download
    // starving them is not a fault.
    const esp_task_wdt_config_t wdt = {
        .timeout_ms     = 10000,
        .idle_core_mask = 0,
        .trigger_panic  = true,
    };
    ESP_ERROR_CHECK(esp_task_wdt_reconfigure(&wdt));

    // OTA health gate. With CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y a freshly
    // OTA-flashed image starts in ESP_OTA_IMG_PENDING_VERIFY; the bootloader
    // rolls back to the previous slot on the next reboot unless we mark this
    // image valid. We only flip the bit after a 30 s healthy run — long
    // enough for boot crashes / WiFi-AP failures to surface as a panic-
    // reboot, short enough that the user isn't stuck on a half-validated
    // image. USB-flashed images already start VALID; the call is a no-op
    // for them, so this is unconditional.
    {
        const esp_partition_t* running = esp_ota_get_running_partition();
        esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
        if (running) esp_ota_get_state_partition(running, &state);
        ESP_LOGI(TAG, "OTA running slot=%s state=%d",
                 running ? running->label : "?", static_cast<int>(state));
        if (state == ESP_OTA_IMG_PENDING_VERIFY) {
            static esp_timer_handle_t ota_valid_timer = nullptr;
            const esp_timer_create_args_t args = {
                .callback = [](void*) {
                    // Surviving 30 s is not enough: a build that boots but has
                    // no access point could never be updated again.
                    const unsigned ram = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
                    if (!wifi_ap::started() || ram < kOtaMinInternalRam) {
                        ESP_LOGE("ota_valid", "unhealthy (ap=%d, ram=%u), rolling back",
                                 wifi_ap::started() ? 1 : 0, ram);
                        esp_ota_mark_app_invalid_rollback_and_reboot();
                        return;
                    }
                    const esp_err_t e = esp_ota_mark_app_valid_cancel_rollback();
                    if (e == ESP_OK) {
                        ESP_LOGI("ota_valid", "image marked VALID — rollback cancelled");
                    } else {
                        ESP_LOGW("ota_valid", "mark_app_valid_cancel_rollback failed: 0x%x", e);
                    }
                },
                .arg = nullptr,
                .dispatch_method = ESP_TIMER_TASK,
                .name = "ota_valid",
                .skip_unhandled_events = false,
            };
            if (esp_timer_create(&args, &ota_valid_timer) == ESP_OK) {
                esp_timer_start_once(ota_valid_timer, 30LL * 1000 * 1000);
                ESP_LOGI(TAG, "OTA mark-valid scheduled in 30 s");
            }
        }
    }

    // Persisted config. init() must land before the UartBus ctors below so
    // saved bauds apply on this very boot (it also runs the v1->v2 schema
    // migration that seeds the port_cfg blob).
    config_store::init();

    // Recovery button (V3.2). Held at power-on for 5 s and released = full
    // factory reset; a button stuck low for 30 s boots normally instead. Runs
    // after config_store::init() so the reset can reach NVS, and before
    // anything reads config. No-op (returns at once) without the button.
    if (board_ui::run_boot_gesture() == board_ui::BootAction::FactoryReset) {
        config_store::factory_reset();
        esp_restart();
    }
    // LED brightness from NVS (On / Dim / Off; absent = On).
    {
        int led_mode = 0;
        if (config_store::load_led_mode(led_mode))
            board_ui::set_led_mode(static_cast<board_ui::LedMode>(led_mode));
    }
    // LEDs + runtime long-press (10 s, then release = clear the WiFi
    // credentials only). What the LEDs show comes from the health source set
    // further down, once telemetry and the session manager exist.
    board_ui::start([] {
        config_store::clear_wifi_credentials();
        esp_restart();
    });

    // USB-A charge port. Until here IO40 sits at its reset default and R19
    // keeps the port on; init() applies the stored setting. Faults (not PROG-
    // mode reverse voltage, not a phone at the limit), back-offs and a dead
    // port show on the status LED.
    {
        bool charge_on = true;
        config_store::load_charge_enabled(charge_on);  // absent = on
        charge_port::init({.fault  = CHARGE_FAULT_PIN,
                           .enable = CHARGE_EN_PIN,
                           .vbus   = VBUS_SENSE_PIN},
                          charge_on);
        charge_port::start([](bool alarm) { board_ui::set_fault(alarm); });
    }

    // V3 port_cfg blob is the authoritative per-port config — the Ports tab
    // writes it via POST /api/config and a reboot applies it here. Loaded
    // BEFORE the bus ctors so baud/filter from the Ports tab actually reach
    // the hardware. live_ports() direct access is boot-only-safe (no tasks
    // yet). Legacy keys (baud_instr / instr_filt) remain the fallback when
    // the blob is absent (pre-migration / factory reset).
    const bool have_port_cfg =
        config_store::load_port_cfg(port_config::live_ports());

    int flarm_baud = FLARM_BAUD;
    config_store::load_baud_flarm(flarm_baud);  // FLARM baud: legacy key + autobaud own this; port_cfg[0].baud is display-only for now

    int instr_baud = INSTR_BAUD;
    if (have_port_cfg && port_config::live_ports()[1].baud_rate != 0) {
        instr_baud = static_cast<int>(port_config::live_ports()[1].baud_rate);
    } else {
        config_store::load_baud_instr(instr_baud);
    }
    int instr2_baud = INSTR2_BAUD;
    if (have_port_cfg && port_config::live_ports()[2].baud_rate != 0) {
        instr2_baud = static_cast<int>(port_config::live_ports()[2].baud_rate);
    }

    // UART1 byte-trace diagnostic flag (router-side atomic). Default off; a
    // running investigation that's been flipped via /api/debug/uart-trace
    // survives a reboot via this NVS hydration.
    bool uart1_trace = false;
    config_store::load_uart1_trace(uart1_trace);
    router::set_uart1_byte_trace(uart1_trace);
    if (uart1_trace) ESP_LOGW(TAG, "UART1 byte trace ENABLED at boot (NVS)");

    // What the bridge sends to INSTR1. Source of truth is port_cfg[1]
    // (filter_mode + pass_mask, set on the Ports page); the legacy instr_filt
    // key is the fallback. Filter values: 0 nothing, 1 traffic and GPS,
    // 2 GPS only, 3 traffic only, 4 everything, 5 custom (pass_mask).
    int instr_filter_raw = static_cast<int>(port_config::Filter::GpsOnly);
    std::uint16_t instr_custom_mask = 0;
    if (have_port_cfg) {
        instr_filter_raw  = port_config::live_ports()[1].filter_mode;
        instr_custom_mask = port_config::live_ports()[1].pass_mask;
    } else {
        config_store::load_instr_filter(instr_filter_raw);
    }
    if (instr_filter_raw < 0
            || instr_filter_raw > static_cast<int>(port_config::Filter::Custom)) {
        ESP_LOGW(TAG, "instr_filter NVS value %d invalid, using GpsOnly",
                 instr_filter_raw);
        instr_filter_raw = static_cast<int>(port_config::Filter::GpsOnly);
    }
    std::uint16_t instr_pass_mask = port_config::pass_mask_for(
        static_cast<std::uint8_t>(instr_filter_raw), instr_custom_mask);
    // Only an instrument is sent the Goto waypoint (see pass_mask_for_port).
    if (have_port_cfg
            && port_config::live_ports()[1].role
                   != static_cast<std::uint8_t>(port_config::Role::InstrumentIn)) {
        instr_pass_mask = static_cast<std::uint16_t>(
            instr_pass_mask & ~port_config::kPassRmb);
    }

    // No port_cfg blob: a new board (NVS stamped straight at the current
    // schema, so the v1->v2 migration that seeds the blob never runs) or a
    // factory reset. Fill the live array with what the ports actually run, so
    // GET /api/ports reports real values instead of zeros. With zeros the
    // Ports tab showed a blank baud and every Apply failed with "baud invalid"
    // (bench 2026-11-10), and INSTR1 did not get the waypoint. Not persisted;
    // the first Ports-tab save writes the blob.
    if (!have_port_cfg) {
        auto& ports = port_config::live_ports();
        ports = port_config::migrate_from_v1(instr_filter_raw,
                                             static_cast<std::uint32_t>(instr_baud));
        ports[0].baud_rate = static_cast<std::uint32_t>(flarm_baud);
        ports[2].baud_rate   = static_cast<std::uint32_t>(instr2_baud);
        ports[2].filter_mode = static_cast<std::uint8_t>(port_config::Filter::GpsOnly);
        ESP_LOGI(TAG, "no port_cfg in NVS — using defaults (INSTR1 %d Bd, instrument)",
                 instr_baud);
    }

    static uart_bus::UartBus flarm_bus({
        .port              = FLARM_UART,
        .baud              = flarm_baud,
        .tx_pin            = FLARM_TX,
        .rx_pin            = FLARM_RX,
        .rx_buf_size       = 2048,
        .tx_buf_size       = 512,
        .event_queue_depth = 20,
    });
    static uart_bus::UartBus instr_bus({
        .port              = INSTR_UART,
        .baud              = instr_baud,
        .tx_pin            = INSTR_TX,
        .rx_pin            = INSTR_RX,
        .rx_buf_size       = 1024,
        // Holds the port's send budget (at most 1536 bytes waiting, see
        // port_config::TxBudget) plus the driver's bookkeeping per line.
        .tx_buf_size       = 4096,
        .event_queue_depth = 20,
    });
    // INSTR2 (UART2 -> IO11/IO12 -> P3) instrument channel. Constructing the
    // bus performs the uart_set_pin to the V3 INSTR2 pins. The nav emitter
    // fans the selected $GPRMB to this bus when port_cfg[2] is
    // role=InstrumentIn + forward_waypoint=true; by default port[2] is
    // Disabled, so this stays silent until the pilot configures it.
    static uart_bus::UartBus instr2_bus({
        .port              = INSTR2_UART,
        .baud              = instr2_baud,
        .tx_pin            = INSTR2_TX,
        .rx_pin            = INSTR2_RX,
        .rx_buf_size       = 1024,
        // Holds the port's send budget (at most 1536 bytes waiting, see
        // port_config::TxBudget) plus the driver's bookkeeping per line.
        .tx_buf_size       = 4096,
        .event_queue_depth = 20,
    });

    // Telemetry singleton — declared up-front so the BLE mock_tap lambda
    // (created below) can capture it by reference. On-device writers are
    // the router's flarm_rx task AND (while the FLARM isn't wired) the
    // BLE mock generator via mock_tap.
    static telemetry::Telemetry tel;

    // Nav target must land before the nav emitter task starts reading it.
    // (config_store::init() already ran up-top for the baud override.)
    config_store::load_nav_target();

    // (port_cfg blob already loaded up-top, before the UART bus ctors, so the
    // Ports-tab baud/filter reach the hardware on this boot.)

    // SD card — no-op when CONFIG_CFB_SD_ENABLE=n. When enabled, init() sets
    // up card-detect on GPIO18 + mounts /sdcard if a card is present + spawns
    // a watchdog task for hot-swap.
    sd_store::init();

    // Boot-time SD-OTA scan. Looks for /sdcard/firmware/*.bin; if any is a
    // different ESP image than the one we're running (sha256 comparison)
    // and not the one we already attempted (NVS-cached), it gets flashed
    // and we esp_restart() into the new image. The 30 s mark-valid timer
    // a few lines above guards against bad images: a rolled-back boot
    // sees the renamed `.flashed` file + the NVS sha and skips. No-op
    // when SD is unmounted or the firmware/ dir is empty.
    firmware_ota::scan_and_flash_on_boot();

    wp_store::init();
    pilot_store::init();
    task_store::init();

    // Bring up WiFi + BLE + HTTP portal first so the phone-facing surfaces
    // are reachable in ~1 s regardless of whether a FLARM is attached.
    // FLARM recovery (blocks up to listen_ms + recover_ms ≈ 53 s when no
    // FLARM responds) runs after.
    wifi_ap::Config wcfg{};
    {
        std::string ssid, pass;
        if (config_store::load_wifi_ssid(ssid) && !ssid.empty() && ssid.size() <= 32) {
            wcfg.ssid = ssid;
        } else {
            // No pilot override: make the default SSID unique per device so two
            // bridges in range don't collide. Suffix = last 2 bytes of the
            // softAP MAC, e.g. "OpenSoaringBridge-8D3A". esp_read_mac reads
            // efuse and needs no WiFi init, so it's safe here pre-start().
            std::uint8_t mac[6] = {};
            if (esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP) == ESP_OK) {
                char suffix[5];
                std::snprintf(suffix, sizeof(suffix), "%02X%02X", mac[4], mac[5]);
                wcfg.ssid += "-";
                wcfg.ssid += suffix;
            }
        }
        // Default: the unit's own password, made once from the hardware RNG and
        // kept through factory reset and the recovery button. Printed on the
        // unit's label; also shown on the portal's Wi-Fi page and here on the
        // USB console for whoever builds the unit.
        std::string unit_pass;
        if (config_store::unit_password(unit_pass)) {
            wcfg.password = unit_pass;
            ESP_LOGI(TAG, "WiFi: this unit's own password is %s", unit_pass.c_str());
        } else {
            ESP_LOGE(TAG, "WiFi: no unit password (NVS fault), using the compiled fallback");
        }
        if (config_store::load_wifi_pass(pass)) {
            // Validate: empty = open AP, 8..63 = WPA2. Reject anything out of
            // range (falls back to the unit password). Guard against a
            // malformed NVS entry locking the pilot out.
            if (pass.empty()) {
                wcfg.password  = "";
                wcfg.open_auth = true;
            } else if (pass.size() >= 8 && pass.size() <= 63) {
                wcfg.password  = pass;
                wcfg.open_auth = false;
            } else {
                ESP_LOGW(TAG, "stored WiFi pass length %zu invalid — using default",
                         pass.size());
            }
        }
    }
    wifi_ap::start(wcfg);

    // BLE/WiFi share one antenna under SW-coex; without a preference, the
    // arbiter splits airtime ~evenly which lets BLE adv/notify defer enough
    // WiFi packets to cause SYN-ACK timeouts and seconds-long GPRMB delays
    // (bench, 2026-04-26). Bias toward WiFi — TCP latency drops dramatically;
    // BLE only loses a few percent of advertising slots.
    esp_coex_preference_set(ESP_COEX_PREFER_WIFI);

    // Captive-portal DNS hijack: any DNS query from a connected phone
    // resolves to our AP IP, so the phone's OS-level connectivity check
    // (Android: connectivitycheck.gstatic.com, iOS: captive.apple.com) lands
    // on our HTTP server. The HTTP catch-all in http_api answers the probe
    // with a redirect, which fires the captive-portal browser popup.
    captive_portal::start();

    // Session manager comes up BEFORE the TCP server so we can pass it in
    // for bincom-passthrough mode (XCSoar / LK8000 "download flights" over
    // TCP :2000 drives the FLARM bincom protocol directly).
    static session_manager::SessionManager session_mgr(flarm_bus);
    // Post-MSG_EXIT wait policy: PowerFLARM (hw_major >= 4) resumes NMEA
    // sub-second; there's no point camping on the UART lock for long.
    // Classic (1-3) reboots: 32 s on one bench unit, 51–60 s on another
    // (2026-11-11); the owner allows 120 s. The wait ends at the first valid NMEA
    // line. Until $PFLAV arrives (hw_major = 0) we assume Classic to be safe.
    session_mgr.set_recover_ms_fn([]{
        const int hw = tel.state().hw_major;
        return hw >= 4 ? 3000 : 120000;
    });

    // RMB arbiter — external $GPRMB sources (TCP, BLE) override the
    // bridge-computed go-to-waypoint sentence. Declared before the TCP
    // server + BLE component so their inbound callbacks can submit into it.
    static rmb_arbiter::Arbiter arbiter;
    g_arbiter = &arbiter;

    // Resolve each port's TCP listener (V3β.2): the per-port blob value wins;
    // else the legacy device key (tcp_port_f / tcp_port_l) for back-compat;
    // else the role default (FLARM 2000 / INSTR1 8880 / INSTR2 8881). The
    // result goes back into the live array, so /api/ports and /api/config
    // report the port the listener really bound.
    auto resolve_tcp = [&](std::size_t idx, bool (*load_legacy)(int&)) -> int {
        int legacy = 0;
        if (load_legacy) load_legacy(legacy);
        auto ports = port_config::snapshot();
        ports[idx].tcp_port = port_config::resolve_tcp_port(
            idx, have_port_cfg ? ports[idx].tcp_port : std::uint16_t{0}, legacy);
        port_config::update(ports);
        return ports[idx].tcp_port;
    };
    int tcp_flarm_port_cfg = resolve_tcp(0, &config_store::load_tcp_port_flarm);
    int tcp_lx_port_cfg    = resolve_tcp(1, &config_store::load_tcp_port_lx);
    int tcp_instr2_port_cfg = resolve_tcp(2, nullptr);  // no legacy key for INSTR2
    // Each TCP client costs about 9 KB of internal RAM in task stacks, so these
    // slots are a RAM budget: all five leave about 20 KB for the portal and BLE.
    // A new client replaces the oldest, so a reconnecting app always gets in.
    // FLARM port — bincom-capable, FLARM-origin output, FLARM-bound input.
    static tcp_nmea::TcpServer tcp_server(
        tcp_flarm_port_cfg, /*max_clients=*/3, &session_mgr,
        [](std::string_view line) { route_flarm_port_line(line); });
    tcp_server.start();
    // LX port — no bincom (passthrough_mgr_=nullptr makes TcpClient drop
    // non-`$` first bytes silently), LX-origin output, LX-bound input.
    static tcp_nmea::TcpServer tcp_lx_server(
        tcp_lx_port_cfg, /*max_clients=*/1, /*passthrough_mgr=*/nullptr,
        [](std::string_view line) { route_lx_port_line(line); });
    tcp_lx_server.start();

    // INSTR2 port — no bincom (passthrough_mgr=nullptr), INSTR2-origin output
    // (instr2_rx_task fans here), INSTR2-bound input. Surfaces the second
    // instrument on its own TCP port; default 8881 (configurable, Ports tab).
    static tcp_nmea::TcpServer tcp_instr2_server(
        tcp_instr2_port_cfg, /*max_clients=*/1, /*passthrough_mgr=*/nullptr,
        [](std::string_view line) { route_instr2_port_line(line); });
    tcp_instr2_server.start();

    // Phase W9: BLE-NMEA peripheral. HM-10 0xFFE0/0xFFE1 shape so SeeYou
    // Navigator / Oudie N / XCSoar-BLE connect. Real FLARM NMEA via the
    // router line observer; mock generator stays off in production.
    // ble.enabled portal toggle lets the pilot turn the radio off entirely
    // (saves ~21 KB heap + antenna-coex pressure) for WiFi-only setups.
    bool ble_enabled = true;
    config_store::load_ble_enabled(ble_enabled);  // best-effort; default on
    bool ble_include_lx = false;
    config_store::load_ble_include_lx(ble_include_lx);  // default off
    if (ble_enabled) {
        // Same suffix as the default SSID, so the two names of one unit match
        // and two bridges in range stay apart. ble_nmea keeps the pointer.
        static char ble_name[24] = "FLARM-OSB";
        std::uint8_t ble_mac[6] = {};
        if (esp_read_mac(ble_mac, ESP_MAC_WIFI_SOFTAP) == ESP_OK) {
            std::snprintf(ble_name, sizeof(ble_name), "FLARM-OSB-%02X%02X",
                          ble_mac[4], ble_mac[5]);
        }
        ble_nmea::start(ble_nmea::Config{
            // FLARM BT link convention is "FLARM-XXXXXX". SeeYou Navigator and
            // similar FLARM-aware apps filter their picker by a `FLARM-` prefix
            // — anything else is dropped from the list, even if the GATT
            // service UUID matches. Stay inside that convention so we appear
            // alongside genuine FLARM peripherals. (Bench 2026-05-08: SeeYou
            // Navigator silent on `CFB-FLARM-01`.)
            .device_name     = ble_name,
            .mock_hz         = 0,      // real FLARM now feeds telemetry via the router;
                                       // mock would pollute the LiveState so it's off.
            .mock_tap        = nullptr,
            .inbound_line_cb = [](std::string_view line) {
                route_ble_inbound_line(line);
            },
        });
    } else {
        ESP_LOGI(TAG, "BLE disabled by config (ble.enabled=false) — skipping NimBLE init");
    }

    // RF test mode (portal: More > RF test). Started here, before the FLARM
    // autobaud sweep below, so RSSI and dropouts are counted from the first
    // client join even with no FLARM wired. The dummy stream goes straight to
    // the phone-facing sinks and deliberately skips the router: telemetry, the
    // nav emitter and the instrument UARTs must never see the fake position.
    rf_test::start({
        .stream_line = [](std::string_view line) {
            tcp_server.push_line(line);
            ble_nmea::push_nmea_line(line);
        },
        .real_nmea_active = [] {
            return tel.classify_link(esp_timer_get_time(), /*bincom_in_progress=*/false)
                   == telemetry::LinkMode::Nmea;
        },
        .publish = [](const std::string& json) { ws_server::broadcast_rf(json); },
        .ble_enabled = ble_enabled,
    });

    // Two-port architecture: flarm_sink → :2000, lx_sink → :4000. The
    // instr_filter mode (default GPS only) decides which sentence classes
    // reach UART2 — keeps the LX160's 4800-baud line clear so spring-switch
    // MC edits aren't drowned by FLARM traffic / double-GPS from clients.
    static router::Router r(flarm_bus, instr_bus,
                            /*flarm_sink=*/&tcp_server,
                            /*lx_sink=*/&tcp_lx_server,
                            &session_mgr,
                            /*instr_baud=*/instr_baud,
                            /*instr_pass_mask=*/instr_pass_mask);
    g_router    = &r;
    g_instr_bus = &instr_bus;
    // One observer feeds four consumers: telemetry (drives /api/status +
    // nav emitter), BLE peripheral (subscribed phones), and the WebSocket
    // broadcaster (live status page + NMEA tail). With the mock generator
    // disabled, this is the only path that populates any of them.
    r.set_line_observer([](std::string_view line) {
        tel.on_line(line, esp_timer_get_time());
        // What apps may send to the FLARM depends on it (port_config/app_link.hpp).
        port_config::set_airborne(tel.airborne());
        ble_nmea::push_nmea_line(line);
        ws_server::broadcast_nmea(line);
    });
    // Optional LX → BLE fan-out, gated by the ble.include_lx portal toggle.
    // ble_nmea::push_nmea_line() is a non-blocking enqueue (drops on full),
    // so a slow BLE link can't stall instr_rx_task and starve TCP.
    if (ble_enabled && ble_include_lx) {
        r.set_lx_line_observer([](std::string_view line) {
            ble_nmea::push_nmea_line(line);
        });
        ESP_LOGI(TAG, "BLE LX-passthrough enabled (ble.include_lx=true)");
    }

    // INSTR2 as a second FLARM-stream consumer: unless port_cfg[2] says
    // "Not used", the router also fans FLARM-origin lines to instr2_bus under
    // INSTR2's own pass mask. Until 2026-11-23 only role=instrument was
    // attached, so "ADS-B out" and "Logger" on P3 sent nothing. Attached before r.start(); a Ports-page
    // change applies via the post-save reboot like every other port_cfg setting.
    {
        const auto ports_snap = port_config::snapshot();
        const auto& p2 = ports_snap[2];
        if (p2.role != static_cast<std::uint8_t>(port_config::Role::Disabled)) {
            const std::uint16_t f2 = port_config::pass_mask_for_port(p2);
            // rx_sink = the INSTR2 TCP server → also READ INSTR2's RX and fan
            // it out on :8881 (V3β.2), symmetric with INSTR1 → lx_sink.
            r.set_secondary_instr_sink(&instr2_bus, f2, &tcp_instr2_server);
            ESP_LOGI(TAG, "INSTR2 instrument I/O enabled (filter=%u, pass=0x%04x, rx→:%d)",
                     static_cast<unsigned>(p2.filter_mode),
                     static_cast<unsigned>(f2), tcp_instr2_port_cfg);
        }
    }

    // Per-port live NMEA monitor → WS (Ports-tab monitor panels). One hook
    // covers all three ports and both directions; the portal filters by port
    // client-side. Fires per line but no-ops until a WS client is attached.
    // Set before r.start() (the RX tasks capture monitor_observer_ by then).
    r.set_nmea_monitor([](std::uint8_t port, bool tx, std::string_view line) {
        ws_server::broadcast_nmea_tagged(port, tx, line);
    });

    // FLARM-side baud auto-detection. Sweeps 4800/9600/19200/38400/57600/115200
    // looking for two checksum-valid NMEA frames within 2 s. On a lock at a
    // non-stored rate, persists to NVS so subsequent boots come up faster.
    // Runs *before* r.start() so nothing else is consuming UART1 bytes.
    {
        const auto ab = router::detect(flarm_bus, flarm_baud);
        tel.set_flarm_baud(ab.baud, ab.detected, ab.changed_from_stored);
        if (ab.detected && ab.changed_from_stored) {
            config_store::save_baud_flarm(ab.baud);
            ESP_LOGI(TAG, "auto-baud: FLARM rate persisted to NVS as %d", ab.baud);
            flarm_baud = ab.baud;
        }
    }
    // The same search again at run time: a FLARM powered through the bridge is
    // still starting during the sweep above. The NVS write gets its own task;
    // flarm_rx has a 4 KB stack and must not wait for flash.
    r.set_baud_found_handler([](int baud) {
        tel.set_flarm_baud(baud, true, true);
        xTaskCreate([](void* arg) {
            const int b = static_cast<int>(reinterpret_cast<std::intptr_t>(arg));
            config_store::save_baud_flarm(b);
            ESP_LOGI(TAG, "auto-baud: FLARM rate found at run time, saved as %d", b);
            vTaskDelete(nullptr);
        }, "baud_save", 4096, reinterpret_cast<void*>(static_cast<std::intptr_t>(baud)),
           2, nullptr);
    });
    r.start();

    // Non-blocking bincom-wedge recovery: runs in a background task. The
    // router is already up, so if NMEA is flowing it's visible via telemetry
    // within milliseconds and recovery is a cheap no-op. If the UART is
    // silent, the task sends MSG_EXIT via SessionManager (which handles the
    // router yield) without blocking any other startup.
    router::start_boot_recovery_task(session_mgr, []{
        return tel.state().nmea_lines_total > 0;
    });

    // What the LEDs show (board_ui/logic.hpp): red blinks when no FLARM data
    // arrives, green is steady with a phone or tablet connected and flickers
    // during a download session. A recovery is not a session here either: the
    // bridge is then waiting for a FLARM, which is "no FLARM data".
    board_ui::set_health_source([]() -> board_ui::Health {
        board_ui::Health h;
        h.flarm_data = tel.classify_link(esp_timer_get_time(), /*bincom_in_progress=*/false)
                       == telemetry::LinkMode::Nmea;
        h.session    = session_mgr.download_session_active();
        h.client     = (wifi_ap::started() && wifi_ap::current_clients() > 0) || ble_nmea::subscribed();
        return h;
    });

    static http_api::HttpApi http(session_mgr, tcp_server, tcp_lx_server,
                                  r, tel, arbiter);
    http.set_instr2_tcp(&tcp_instr2_server);
    http.start();
    // When the real FLARM is wired, add a second router observer that forwards
    // every line to ble_nmea::push_nmea_line(); disable the mock_hz generator.

    // Nav emitter — pushes the arbiter-selected $GPRMB to the LX160 on UART2
    // and mirrors on BLE. External (TCP / BLE) sources override the
    // bridge-computed go-to-waypoint when fresh; force_bridge flips the
    // arbiter into pilot-override mode. Silent when no usable source exists.
    // V3: two instrument taps — INSTR1 (port_cfg[1], UART0/instr_bus) and
    // INSTR2 (port_cfg[2], UART2/instr2_bus). Each fans out only when its live
    // port_config says role=InstrumentIn + forward_waypoint.
    static NavEmitterCtx nav_ctx{
        .tel = &tel, .arb = &arbiter, .router = &r,
        .taps = {{ {&instr_bus, 1}, {&instr2_bus, 2} }},
        .n_taps = 2,
    };
    xTaskCreate(&nav_emitter_task, "nav_emit", 4096, &nav_ctx, 4, &g_nav_emitter_handle);

    // bincom_smoke_task disabled: the auto-firing T+30 s list_flights opens a
    // bincom session, which issues MSG_EXIT on scope exit → FLARM enters its
    // ~50 s reboot. If a TCP client (XCSoar) connects during that window, it
    // sees "connection reset by peer". The same functionality is now available
    // on-demand via HTTP (`/api/flights`) and CLI (`flarm_live`).

    // Boot diagnostic + regression guard: app_main runs the whole init path on
    // the main task stack (peak ~3580 B). Logging the high-water at every boot
    // catches any future init addition that erodes the CONFIG_ESP_MAIN_TASK_STACK_SIZE
    // margin before it becomes a boot-loop in the field.
    ESP_LOGI(TAG, "main task stack high-water: %u bytes free (of %d configured)",
             static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)),
             CONFIG_ESP_MAIN_TASK_STACK_SIZE);

    // Returning ends the main task and frees its stack. Everything the other
    // tasks use is static above, and must stay so.
}
