#include "http_api/server.hpp"

#include "internal.hpp"

#include <cstdint>
#include <string>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <lwip/sockets.h>

#include <cstdlib>

#include "board_ui/board_ui.hpp"
#include "config_store/config_store.hpp"
#include "flarm_session/pflac.hpp"
#include "router/router.hpp"
#include "telemetry/live_state.hpp"
#include "ws_server/server.hpp"

namespace http_api {

using namespace http_api::detail;

// ---- FLARM configuration (Phase 5a real) ---------------------------------

// Probe every known key and build the capabilities JSON fresh. Holds the
// flarm-write mutex for the duration so a concurrent POST /api/flarm/settings
// can't interleave its $PFLAC lines with our probe stream.
//
// Cost on Classic FLARM v7.4.3: ~10 s (20 supported keys @ ~100-200 ms +
// 13 unsupported @ CAPS_PROBE_TIMEOUT_MS). Result persists to NVS keyed by
// SER+SWVER so subsequent boots can skip this with a single fast probe; see
// try_hydrate_caps_from_nvs_locked().
void HttpApi::refresh_capabilities_locked() {
    const auto keys = flarm_session::pflac_known_keys();

    // Pre-probe DEVTYPE so we know the device class before walking the
    // key list. The wipe commands map cleanly per FTD-014 §3.1.24-26:
    //   CLEARMEM   — Classic FLARM-based devices only
    //   CLEARLOGS  — PowerFLARM-based devices only
    //   CLEAROBST  — PowerFLARM-based devices only
    // R-probe-result alone is unreliable: some firmwares (PowerMouse
    // observed) silently ignore $PFLAC,R,CLEARLOGS instead of returning
    // Error per spec, so the bridge would mis-flag them as unsupported.
    // Authoritative DEVTYPE taxonomy is FTD-014 §4.1.2; resellers add
    // their own prefix on top — observed: "LXNAV,PowerMouse" for
    // LXNAV's PowerFLARM rebrand. Use substring match so "PowerFLARM"
    // and "PowerMouse" both classify as PowerFLARM-family regardless of
    // vendor prefix. Classic devices have model strings (Flarm04/05/06,
    // Flarm-IGC0X, LX_IGC08, LX06, LXV*, OZ06, OZ_IGC, TRXFLM, SOMAX,
    // FLYTEC) that don't contain either token.
    const auto dt_r = router_.send_and_wait_pflac("DEVTYPE", {}, CAPS_PROBE_TIMEOUT_MS);
    const std::string devtype =
        (dt_r.status == router::PflacResult::Status::Ok) ? dt_r.value : "";
    const bool is_powerflarm =
        devtype.find("PowerFLARM") != std::string::npos ||
        devtype.find("PowerMouse") != std::string::npos;
    const bool is_classic = !devtype.empty() && !is_powerflarm;

    std::string out;
    out.reserve(2048);
    out.push_back('{');
    bool first = true;
    std::string ser, swver;  // discriminator components for NVS persistence
    for (const auto& kk : keys) {
        const router::PflacResult r = router_.send_and_wait_pflac(
            kk.key, {}, CAPS_PROBE_TIMEOUT_MS);
        // Write-only commands (CLEARMEM, CLEARLOGS, CLEAROBST) reply with
        // Error to a $PFLAC,R,<key> probe — the device knows the key but
        // refuses to "read" a side-effect. Treat that as supported so the
        // UI can offer the button. Timeout still means unsupported.
        bool supported =
            (r.status == router::PflacResult::Status::Ok) ||
            (kk.command && r.status == router::PflacResult::Status::Error);

        // Spec-authoritative override for the wipe commands: the FTD-014
        // device-class mapping wins over probe heuristics. Lets us show
        // CLEARLOGS/CLEAROBST on a PowerMouse that swallows R-probes,
        // and hides CLEARMEM on PowerFLARM where it doesn't exist.
        if (kk.key == "CLEARMEM") {
            if (is_classic)         supported = true;
            else if (is_powerflarm) supported = false;
        } else if (kk.key == "CLEARLOGS" || kk.key == "CLEAROBST") {
            if (is_powerflarm)      supported = true;
            else if (is_classic)    supported = false;
        }
        if (!first) out.push_back(',');
        first = false;
        append_json_string(out, kk.key);
        out.append(R"(:{"group":)");
        append_json_string(out, kk.group);
        out.append(R"(,"supported":)");
        out.append(supported ? "true" : "false");
        out.append(R"(,"rw":)");
        out.append((supported && kk.writable) ? "true" : "false");
        if (r.status == router::PflacResult::Status::Ok) {
            out.append(R"(,"value":)");
            append_json_string(out, r.value);
            // FLARM identity values arrive only as PFLAC,A responses — the
            // router's pflac matcher consumes them privately so on_line()
            // never sees them. This loop is the one place where we can
            // capture them and push into telemetry. Each field drives a
            // distinct piece of downstream behaviour:
            //   SER     → last-3 SSS field for FAI IGC names; full serial
            //             for the lowercase non-IGC fallback name.
            //   IGCSER  → 3-char FAI flight-recorder serial when the device
            //             is IGC-approved (FTD-014 §3.3.3). Preferred over
            //             SER's last-3 for FAI long-form names.
            //   CAP     → presence of the "IGC" token gates IGC vs lowercase
            //             non-IGC filename convention.
            //   SWVER   → cap-cache discriminator (see save_caps_to_nvs).
            if (kk.key == "SER") {
                tel_.set_serial_3(r.value);
                tel_.set_serial_full(r.value);
                ser = r.value;
            } else if (kk.key == "IGCSER") {
                tel_.set_igc_serial(r.value);
            } else if (kk.key == "CAP") {
                tel_.set_igc_certified(r.value.find("IGC") != std::string::npos);
            } else if (kk.key == "SWVER") {
                swver = r.value;
            }
        }
        out.push_back('}');
    }
    out.push_back('}');

    // A blanket-failed probe (no SER) must not replace a good cache. It
    // happens whenever the FLARM is briefly unreachable, e.g. while a flight
    // download holds UART1 (bench 2026-11-10: every probe during the download
    // failed and the portal's cards went blank). Keep the good values and
    // retry after the cooldown.
    if (ser.empty() && caps_good_) {
        constexpr int64_t kKeepGoodCooldownUs = 30LL * 1000 * 1000;
        caps_expires_us_ = esp_timer_get_time() + kKeepGoodCooldownUs;
        ESP_LOGW(TAG, "capabilities probe got no SER — keeping the last good "
                      "values, re-probing in 30 s");
        return;
    }
    caps_json_ = std::move(out);
    caps_good_ = !ser.empty();

    // Detect "blanket-failed probe" (FLARM was unreachable / silent during
    // the probe window): SER is one of the most basic FLARM info items;
    // if it didn't reply, none of the rest did either, and the resulting
    // {...all unsupported...} JSON would otherwise live in caps_json_
    // until reboot — every settings page renders blank, every /api/flarm
    // request returns the bogus blob, and the only way out was a manual
    // ↻ Refresh. Cooldown the bad cache for 30 s so the next request
    // re-probes automatically when the FLARM comes back online.
    // NVS persistence is already guarded by the SER+SWVER check below,
    // so a blanket failure can't poison the on-disk cache either.
    constexpr int64_t kProbeRetryCooldownUs = 30LL * 1000 * 1000;
    const bool probe_succeeded = !ser.empty();
    caps_expires_us_ = probe_succeeded ? INT64_MAX
                                       : (esp_timer_get_time() + kProbeRetryCooldownUs);
    if (!probe_succeeded) {
        ESP_LOGW(TAG, "capabilities probe got no SER — FLARM unreachable; "
                      "caching unsupported result for 30 s then re-probing");
    }

    if (!ser.empty() && !swver.empty()) {
        const std::string new_disc = ser + "/" + swver;

        // Hot-swap detection. The aircraft snapshot in cfb_cfg:aircraft
        // (offline display fallback for the Aircraft card) belongs to
        // whichever FLARM was attached when it was saved. If the SER+SWVER
        // discriminator just changed — i.e. the user swapped to a different
        // device — drop the snapshot so the UI doesn't show the prior
        // device's glider type / reg / comp ID until a manual edit. This
        // mirrors the caps-cache invalidation in
        // try_hydrate_caps_from_nvs_locked. The full probe path is the
        // single point that catches both the cold-boot hot-swap (hydrate
        // detects mismatch and falls through here) and the in-session
        // ?force=1 re-probe (hydrate skipped, this runs). The aircraft-
        // identity NVS cache was removed 2026-05-03 (was never wired up
        // beyond this clear-on-hot-swap call); when /api/aircraft is
        // implemented for real, FLARM PFLAC reads will be the source.
        save_caps_to_nvs(caps_json_, new_disc);
    }
}

// Attempt instant hydration from the NVS-cached capabilities. Probes only SER
// + SWVER (~300 ms total) and matches against the saved discriminator. On
// match, populates caps_json_ + caps_expires_us_ and returns true; caller
// can skip the ~10 s full probe entirely. Caller must hold caps_mutex_.
bool HttpApi::try_hydrate_caps_from_nvs_locked() {
    std::string saved_json, saved_disc;
    if (!load_caps_from_nvs(saved_json, saved_disc)) return false;

    const auto ser_r = router_.send_and_wait_pflac("SER",   {}, CAPS_PROBE_TIMEOUT_MS);
    if (ser_r.status != router::PflacResult::Status::Ok) return false;
    const auto sw_r  = router_.send_and_wait_pflac("SWVER", {}, CAPS_PROBE_TIMEOUT_MS);
    if (sw_r.status  != router::PflacResult::Status::Ok) return false;

    const std::string current_disc = ser_r.value + "/" + sw_r.value;
    if (current_disc != saved_disc) {
        ESP_LOGI(TAG, "FLARM caps disc mismatch (saved='%s' current='%s') — full re-probe",
                 saved_disc.c_str(), current_disc.c_str());
        return false;
    }

    // Recover the side-effect of the full probe: SER feeds the IGC filename.
    tel_.set_serial_3(ser_r.value);

    caps_json_ = std::move(saved_json);
    caps_expires_us_ = INT64_MAX;
    caps_good_ = true;
    ESP_LOGI(TAG, "FLARM caps hydrated from NVS (disc='%s')", current_disc.c_str());
    return true;
}

// POST /api/config/factory-reset — wipe config namespace, reboot.
static esp_err_t factory_reset_handler(httpd_req_t* req) {
    (void)read_body(req);
    const bool ok = config_store::factory_reset();
    httpd_resp_set_type(req, CT_JSON);
    httpd_resp_sendstr(req, ok
        ? R"({"ok":true,"reboot_in_s":2})"
        : R"({"ok":false,"error":"nvs_erase_all failed"})");
    if (ok) schedule_reboot(2000, "fr_reboot");
    return ESP_OK;
}

// GET /api/debug/tasks — free stack per task at its lowest point, so the bench
// can fail a build that runs a task close to overflow.
static esp_err_t debug_tasks_handler(httpd_req_t* req) {
    const UBaseType_t cap = uxTaskGetNumberOfTasks() + 4;
    auto* tasks = static_cast<TaskStatus_t*>(heap_caps_malloc_prefer(
        cap * sizeof(TaskStatus_t), 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT));
    if (!tasks) return send_json_error(req, "500 Internal Server Error", "no memory");
    const UBaseType_t n = uxTaskGetSystemState(tasks, cap, nullptr);
    std::string body = "[";
    char item[64];
    for (UBaseType_t i = 0; i < n; ++i) {
        std::snprintf(item, sizeof(item), R"(%s{"name":"%s","stack_free":%u})",
                      i ? "," : "", tasks[i].pcTaskName,
                      static_cast<unsigned>(tasks[i].usStackHighWaterMark));
        body += item;
    }
    body += ']';
    heap_caps_free(tasks);
    httpd_resp_set_type(req, CT_JSON);
    return httpd_resp_send(req, body.data(), static_cast<ssize_t>(body.size()));
}

// POST /api/debug/led?duty=N — bench tool for tuning the Dim level
// (kDutyDim) on a board: both LEDs steady at duty N (0..1023); duty=-1 or no
// duty returns to normal. RAM only, gone after a reboot.
static esp_err_t debug_led_handler(httpd_req_t* req) {
    char q[32] = {}, v[12] = {};
    int duty = -1;
    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK &&
        httpd_query_key_value(q, "duty", v, sizeof(v)) == ESP_OK) {
        duty = std::atoi(v);
    }
    board_ui::set_led_preview(duty);
    char body[32];
    std::snprintf(body, sizeof(body), R"({"duty":%d})", duty);
    httpd_resp_set_type(req, CT_JSON);
    return httpd_resp_send(req, body, HTTPD_RESP_USE_STRLEN);
}

// GET/POST /api/debug/uart-trace — flip the router's UART1 byte-trace at
// runtime. POST body is `{"enabled":true|false}`. The change applies to the
// next line read/written and persists to NVS so an investigation survives a
// reboot. No restart required — the rx/tx tasks read the atomic on every
// line. Returns the live state in both directions.
static esp_err_t uart_trace_handler(httpd_req_t* req) {
    if (req->method == HTTP_POST) {
        const auto raw = read_body(req, 256);
        if (raw.empty()) return send_json_error(req, "400 Bad Request", "empty or oversized body");
        cJSON* root = cJSON_ParseWithLength(raw.data(), raw.size());
        if (!root || !cJSON_IsObject(root)) {
            if (root) cJSON_Delete(root);
            return send_json_error(req, "400 Bad Request", "body must be JSON object");
        }
        cJSON* ej = cJSON_GetObjectItemCaseSensitive(root, "enabled");
        if (!ej || !cJSON_IsBool(ej)) {
            cJSON_Delete(root);
            return send_json_error(req, "400 Bad Request", "missing bool 'enabled'");
        }
        const bool enabled = cJSON_IsTrue(ej);
        cJSON_Delete(root);

        router::set_uart1_byte_trace(enabled);
        // Persist best-effort. A failed save still leaves the runtime flag
        // applied so the user gets immediate trace; the NVS warn is logged.
        if (!config_store::save_uart1_trace(enabled)) {
            ESP_LOGW(TAG, "uart-trace: runtime applied but NVS persist failed");
        }
        ESP_LOGW(TAG, "UART1 byte trace %s via /api/debug/uart-trace",
                 enabled ? "ENABLED" : "disabled");
    }

    char body[64];
    std::snprintf(body, sizeof(body),
                  R"({"enabled":%s})",
                  router::uart1_byte_trace_enabled() ? "true" : "false");
    httpd_resp_set_type(req, CT_JSON);
    return httpd_resp_sendstr(req, body);
}

// ---- Server lifecycle -----------------------------------------------------

void HttpApi::start(int port) {
    if (!caps_mutex_)        caps_mutex_        = xSemaphoreCreateMutex();
    if (!flarm_write_mutex_) flarm_write_mutex_ = xSemaphoreCreateMutex();
    configASSERT(caps_mutex_ && flarm_write_mutex_);

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port      = port;
    cfg.ctrl_port        = 32768;
    // Hitting this cap silently overflows the handler slot pool and produces
    // a boot loop at +1.7 s with no clear error message — see project memory
    // project_httpd_handler_cap.md. We intentionally keep ~40 % headroom so
    // future endpoint additions don't quietly walk us back into that
    // failure mode. RAM cost is ~32 B per slot (≈4 KB at 128 slots), trivial
    // on the S3's 512 KB SRAM. The post-registration usage check below logs
    // a warning if we creep past 80 %, so the next time we approach the
    // limit it shows up as a polite WARN in the monitor instead of a brick.
    cfg.max_uri_handlers = 128;
    cfg.stack_size       = 8192;
    cfg.lru_purge_enable = true;
    cfg.uri_match_fn     = httpd_uri_match_wildcard;
    // Bumped from defaults (7/5) after observed ERR_CONNECTION_RESET +
    // /ws handshake failures under burst load (page refresh while async
    // download in-flight + WS auto-reconnect). 24 fits within
    // CONFIG_LWIP_MAX_SOCKETS=32 with 8 left for non-httpd lwIP users
    // (TCP NMEA listeners on 2000 / 4000, DNS, captive-portal probe).
    // Was 13 against MAX_SOCKETS=16 — that pool ran out as soon as a
    // second client (iPhone Safari) joined an already-active desktop
    // session, with iOS Captive Network Assistant probes adding more.
    cfg.max_open_sockets = 24;
    cfg.backlog_conn     = 10;

    // Session timeouts need to accommodate slow /api/flarm/capabilities
    // probes (first hit can take ~10 s on Classic FLARM with unsupported
    // keys each burning CAPS_PROBE_TIMEOUT_MS).
    cfg.recv_wait_timeout = 30;
    cfg.send_wait_timeout = 30;

    // A custom close_fn owns closing the socket.
    cfg.close_fn = [](httpd_handle_t, int fd) {
        ws_server::on_session_closed(fd);
        ::close(fd);
    };

    // JSON documents are thousands of small nodes. Left on the default
    // allocator they all land in internal RAM, which /api/waypoints alone
    // drained by 45 KB. PSRAM has megabytes to spare.
    cJSON_Hooks json_hooks = {};
    json_hooks.malloc_fn = [](std::size_t size) {
        return heap_caps_malloc_prefer(size, 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT);
    };
    json_hooks.free_fn = heap_caps_free;
    cJSON_InitHooks(&json_hooks);

    ESP_ERROR_CHECK(httpd_start(&server_, &cfg));

    // Enabling CONFIG_HTTPD_WS_SUPPORT=y adds .is_websocket / .handle_ws_control_frames /
    // .supported_subprotocol fields; the classic routes don't use them and C++-style
    // designated init trips -Werror=missing-field-initializers. Suppress locally — safer
    // than touching 19 route literals and arguably the "right" default is zero for all.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
    const httpd_uri_t routes[] = {
        // Static
        { .uri = "/",                       .method = HTTP_GET,  .handler = root_handler,              .user_ctx = this },
        // Runtime telemetry
        { .uri = "/api/status",             .method = HTTP_GET,  .handler = status_handler,            .user_ctx = this },
        // Flights (bincom)
        { .uri = "/api/flights",            .method = HTTP_GET,  .handler = flights_list_handler,      .user_ctx = this },
        // Archive endpoint must register BEFORE the /api/flights/* wildcard
        // so exact-match wins over the flight-index catch-all. Progress is
        // broadcast over /ws (topic:"archive"), not via its own endpoint.
        { .uri = "/api/archive",            .method = HTTP_POST, .handler = archive_download_handler,  .user_ctx = this },
        { .uri = "/api/flights/*",          .method = HTTP_GET,  .handler = flights_download_handler,  .user_ctx = this },
        { .uri = "/api/flights/*",          .method = HTTP_POST, .handler = flight_to_sd_handler,      .user_ctx = this },
        // FLARM config
        { .uri = "/api/flarm/capabilities", .method = HTTP_GET,  .handler = capabilities_handler,        .user_ctx = this },
        { .uri = "/api/flarm/settings",     .method = HTTP_GET,  .handler = flarm_settings_get_handler,  .user_ctx = this },
        { .uri = "/api/flarm/settings",     .method = HTTP_POST, .handler = flarm_settings_post_handler, .user_ctx = this },
        // Settings backup/restore — these are PFLAC config snapshots, NOT
        // FLARM firmware. Naming under /api/flarm/settings/* makes that
        // distinction explicit so a future /api/flarm/firmware/upload
        // doesn't share a confusing prefix.
        { .uri = "/api/flarm/settings/backup",  .method = HTTP_GET,  .handler = flarm_backup_handler,        .user_ctx = this },
        { .uri = "/api/flarm/settings/restore", .method = HTTP_POST, .handler = flarm_restore_handler,       .user_ctx = this },
        { .uri = "/api/flarm/wipe",             .method = HTTP_POST, .handler = flarm_wipe_handler,          .user_ctx = this },
        { .uri = "/api/declaration",        .method = HTTP_POST, .handler = declaration_handler,         .user_ctx = this },
        { .uri = "/api/declaration",        .method = HTTP_GET,  .handler = declaration_get_handler,     .user_ctx = this },
        { .uri = "/api/nav/target",         .method = HTTP_GET,  .handler = nav_target_handler,          .user_ctx = this },
        { .uri = "/api/nav/target",         .method = HTTP_POST, .handler = nav_target_handler,          .user_ctx = this },
        { .uri = "/api/nav/source",         .method = HTTP_GET,  .handler = nav_source_handler,          .user_ctx = this },
        { .uri = "/api/nav/source",         .method = HTTP_POST, .handler = nav_source_handler,          .user_ctx = this },
        // Roster / library
        { .uri = "/api/pilots",             .method = HTTP_GET,  .handler = pilots_handler,            .user_ctx = this },
        { .uri = "/api/pilots",             .method = HTTP_PUT,  .handler = pilots_handler,            .user_ctx = this },
        { .uri = "/api/pilots/export",      .method = HTTP_GET,  .handler = pilots_export_handler,     .user_ctx = this },
        { .uri = "/api/pilots/export",      .method = HTTP_POST, .handler = pilots_export_handler,     .user_ctx = this },
        { .uri = "/api/sd/pilots",          .method = HTTP_GET,  .handler = sd_pilots_handler,         .user_ctx = this },
        { .uri = "/api/tasks",              .method = HTTP_GET,  .handler = tasks_handler,             .user_ctx = this },
        { .uri = "/api/tasks",              .method = HTTP_PUT,  .handler = tasks_handler,             .user_ctx = this },
        { .uri = "/api/tasks/export",       .method = HTTP_GET,  .handler = tasks_export_handler,      .user_ctx = this },
        { .uri = "/api/tasks/export",       .method = HTTP_POST, .handler = tasks_export_handler,      .user_ctx = this },
        { .uri = "/api/sd/tasks",           .method = HTTP_GET,  .handler = sd_tasks_handler,          .user_ctx = this },
        { .uri = "/api/recent-task",        .method = HTTP_GET,    .handler = recent_task_handler,     .user_ctx = this },
        { .uri = "/api/recent-task",        .method = HTTP_DELETE, .handler = recent_task_handler,     .user_ctx = this },
        { .uri = "/api/aircraft",           .method = HTTP_GET,  .handler = aircraft_handler,          .user_ctx = this },
        { .uri = "/api/aircraft",           .method = HTTP_PUT,  .handler = aircraft_handler,          .user_ctx = this },
        { .uri = "/api/waypoints",          .method = HTTP_GET,  .handler = waypoints_handler,         .user_ctx = this },
        { .uri = "/api/waypoints",          .method = HTTP_PUT,  .handler = waypoints_handler,         .user_ctx = this },
        { .uri = "/api/waypoints/preview",  .method = HTTP_POST, .handler = waypoints_preview_handler, .user_ctx = this },
        { .uri = "/api/waypoints/import",   .method = HTTP_POST, .handler = waypoints_import_handler,  .user_ctx = this },
        { .uri = "/api/waypoints/export",   .method = HTTP_GET,  .handler = waypoints_export_handler,  .user_ctx = this },
        { .uri = "/api/waypoints/export",   .method = HTTP_POST, .handler = waypoints_export_handler,  .user_ctx = this },
        { .uri = "/api/sd/waypoints",       .method = HTTP_GET,  .handler = sd_waypoints_handler,      .user_ctx = this },
        // Device config
        { .uri = "/api/config",             .method = HTTP_GET,  .handler = config_handler,            .user_ctx = this },
        { .uri = "/api/config",             .method = HTTP_POST, .handler = config_handler,            .user_ctx = this },
        { .uri = "/api/ports",              .method = HTTP_GET,  .handler = ports_get_handler,         .user_ctx = this },
        { .uri = "/api/config/factory-reset", .method = HTTP_POST, .handler = factory_reset_handler,   .user_ctx = this },
        { .uri = "/api/restart",            .method = HTTP_POST, .handler = restart_handler,           .user_ctx = this },
        { .uri = "/api/debug/uart-trace",   .method = HTTP_GET,  .handler = uart_trace_handler,        .user_ctx = this },
        { .uri = "/api/debug/uart-trace",   .method = HTTP_POST, .handler = uart_trace_handler,        .user_ctx = this },
        { .uri = "/api/debug/tasks",        .method = HTTP_GET,  .handler = debug_tasks_handler,       .user_ctx = this },
        { .uri = "/api/debug/led",          .method = HTTP_POST, .handler = debug_led_handler,         .user_ctx = this },
        // RF test mode
        { .uri = "/api/rf",                 .method = HTTP_GET,  .handler = rf_handler,                .user_ctx = this },
        { .uri = "/api/rf/reset",           .method = HTTP_POST, .handler = rf_reset_handler,          .user_ctx = this },
        { .uri = "/api/rf/stream",          .method = HTTP_POST, .handler = rf_stream_handler,         .user_ctx = this },
        // SD storage (503 when CONFIG_CFB_SD_ENABLE=n or no card mounted)
        { .uri = "/api/sd/status",          .method = HTTP_GET,  .handler = sd_status_handler,         .user_ctx = this },
        { .uri = "/api/sd/igc",             .method = HTTP_GET,  .handler = sd_igc_list_handler,       .user_ctx = this },
        { .uri = "/api/sd/igc/*",           .method = HTTP_GET,    .handler = sd_igc_item_handler,     .user_ctx = this },
        { .uri = "/api/sd/igc/*",           .method = HTTP_DELETE, .handler = sd_igc_item_handler,     .user_ctx = this },
        { .uri = "/api/sd/format",          .method = HTTP_POST, .handler = sd_format_handler,         .user_ctx = this },
        { .uri = "/api/sd/ddb",             .method = HTTP_GET,    .handler = sd_ddb_status_handler,   .user_ctx = this },
        { .uri = "/api/sd/ddb",             .method = HTTP_POST,   .handler = sd_ddb_reload_handler,   .user_ctx = this },
        { .uri = "/api/sd/ddb/*",           .method = HTTP_GET,    .handler = sd_ddb_handler,          .user_ctx = this },
        { .uri = "/api/sd/ddb/*",           .method = HTTP_POST,   .handler = sd_ddb_handler,          .user_ctx = this },
        { .uri = "/api/sd/ddb/*",           .method = HTTP_DELETE, .handler = sd_ddb_handler,          .user_ctx = this },
        // OTA firmware upload
        { .uri = "/api/firmware/info",      .method = HTTP_GET,  .handler = firmware_info_handler,     .user_ctx = this },
        { .uri = "/api/firmware/upload",    .method = HTTP_POST, .handler = firmware_upload_handler,   .user_ctx = this },
        { .uri = "/api/firmware/sd",        .method = HTTP_GET,  .handler = firmware_sd_list_handler,  .user_ctx = this },
        { .uri = "/api/firmware/sd-flash",  .method = HTTP_POST, .handler = firmware_sd_flash_handler, .user_ctx = this },
        // Session lifecycle
        { .uri = "/api/session/close",      .method = HTTP_POST, .handler = session_close_handler,     .user_ctx = this },
        // Session recovery
        { .uri = "/api/recover",            .method = HTTP_POST, .handler = recover_handler,           .user_ctx = this },
        // Captive-portal probe paths. Apple/Android get the 302 redirect so
        // their captive-portal browser auto-opens the bridge UI. Windows
        // (connecttest.txt / ncsi.txt) instead receives the literal body
        // Microsoft expects, which marks the network as "Internet" and
        // suppresses the Edge → msn.com?ocid=wispr launcher; Windows users
        // open http://192.168.4.1 manually. Listed before /* so they win
        // their specific URI matches.
        { .uri = "/hotspot-detect.html",         .method = HTTP_GET, .handler = captive_probe_handler,    .user_ctx = this },
        { .uri = "/library/test/success.html",   .method = HTTP_GET, .handler = captive_probe_handler,    .user_ctx = this },
        { .uri = "/success.txt",                 .method = HTTP_GET, .handler = captive_probe_handler,    .user_ctx = this },
        { .uri = "/ncsi.txt",                    .method = HTTP_GET, .handler = windows_probe_handler,    .user_ctx = this },
        { .uri = "/connecttest.txt",             .method = HTTP_GET, .handler = windows_probe_handler,    .user_ctx = this },
        // The captive-portal `/*` catch-all is intentionally NOT in this
        // array — it has to register AFTER ws_server::attach() so a GET /ws
        // upgrade request is matched by the WebSocket handler first.
    };
#pragma GCC diagnostic pop
    for (const auto& r : routes) {
        ESP_ERROR_CHECK(httpd_register_uri_handler(server_, &r));
    }

    // Slot-pool sanity check. routes[] + catchall + /ws = the full registration
    // count. Warn at ≥ 80 % so we have lead time to act before the next
    // boot-looping cap miss. Compile-time assert prevents shipping firmware
    // that already exceeds the cap.
    constexpr unsigned kRoutesUsed = sizeof(routes) / sizeof(routes[0]) + 2;  // +catchall +/ws
    static_assert(kRoutesUsed < 128, "httpd handler count exceeds cfg.max_uri_handlers — bump cap");
    if (kRoutesUsed * 5 >= cfg.max_uri_handlers * 4) {
        ESP_LOGW(TAG, "httpd handler usage %u/%u (>= 80%%) — consider bumping cfg.max_uri_handlers",
                 kRoutesUsed, cfg.max_uri_handlers);
    } else {
        ESP_LOGI(TAG, "httpd handlers: %u/%u registered", kRoutesUsed, cfg.max_uri_handlers);
    }

    // Phase W1 layer 2: /ws WebSocket broadcaster. Shares the httpd handle
    // so no extra socket / port. Telemetry feeds the status frames; the
    // arbiter feeds the rmb sub-block so the Navigation banner sees live
    // source changes; the router line observer in app_main feeds the NMEA
    // frames.
    ws_server::Config ws_cfg;
    ws_cfg.bincom_active = [this] { return mgr_.download_session_active(); };
    ws_server::attach(server_, tel_, &arb_, ws_cfg);

    // Captive-portal catch-all — registered LAST so /ws + every API and
    // probe path above wins its specific match first. Anything that falls
    // through here gets 302'd to /, which fires the OS captive-portal
    // browser popup on the connecting phone.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
    const httpd_uri_t catchall{
        .uri = "/*", .method = HTTP_GET,
        .handler = captive_redirect_handler, .user_ctx = this,
    };
#pragma GCC diagnostic pop
    ESP_ERROR_CHECK(httpd_register_uri_handler(server_, &catchall));

    ESP_LOGI(TAG, "HTTP API up on :%d (handlers: %u + /ws + /*)",
             port, static_cast<unsigned>(sizeof(routes) / sizeof(routes[0])));
}

void HttpApi::stop() {
    if (server_) {
        httpd_stop(server_);
        server_ = nullptr;
    }
}

}  // namespace http_api
