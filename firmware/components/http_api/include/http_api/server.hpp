#pragma once

#include <cstdint>
#include <mutex>
#include <string>

#include <esp_http_server.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include "rmb_arbiter/arbiter.hpp"
#include "router/router.hpp"
#include "session_manager/manager.hpp"
#include "tcp_nmea/server.hpp"
#include "telemetry/live_state.hpp"

namespace http_api {

// HTTP portal for the bridge. Serves the single-file mobile UI from flash
// and exposes the JSON endpoints the page expects. Phase 5a wires the
// FLARM-config endpoints to `router::send_and_wait_pflac()` for real
// $PFLAC round-trips; SD-backed library endpoints remain stubs until P6b.
class HttpApi {
public:
    HttpApi(session_manager::SessionManager& mgr,
            tcp_nmea::TcpServer& tcp_flarm,
            tcp_nmea::TcpServer& tcp_lx,
            router::Router& router,
            telemetry::Telemetry& tel,
            rmb_arbiter::Arbiter& arbiter)
        : mgr_(mgr), tcp_(tcp_flarm), tcp_lx_(tcp_lx),
          router_(router), tel_(tel), arb_(arbiter) {}

    HttpApi(const HttpApi&)            = delete;
    HttpApi& operator=(const HttpApi&) = delete;

    void start(int port = 80);
    void stop();

    // V3 boards: the INSTR2 TCP server, so /api/status can count its apps.
    // Optional; without it INSTR2 reports 0 clients.
    void set_instr2_tcp(tcp_nmea::TcpServer* s) { tcp_instr2_ = s; }

private:
    // Static
    static esp_err_t root_handler(httpd_req_t* req);

    // Fast-fail check for FLARM-touching endpoints. If the FLARM has been
    // silent on UART1 for >3 s (telemetry::LinkMode::Offline), sends a
    // 503 {"error":"flarm_offline"} response and returns true; the caller
    // must `return ESP_OK` immediately. Otherwise no response is sent and
    // the caller continues normally. Saves the ~13 s timeout that
    // flarm_session::enter_binary_mode() pays before giving up.
    static bool send_503_if_flarm_offline(httpd_req_t* req);

    // Telemetry
    static esp_err_t status_handler(httpd_req_t* req);
    // POST /api/restart — restart the bridge (Settings › Restart bridge).
    static esp_err_t restart_handler(httpd_req_t* req);

    // Flights (bincom)
    static esp_err_t flights_list_handler(httpd_req_t* req);
    static esp_err_t flights_download_handler(httpd_req_t* req);
    // POST /api/flights/<idx> — same bincom download but writes only to the
    // SD card (returns small JSON, not the IGC body). 503 when SD unmounted.
    static esp_err_t flight_to_sd_handler(httpd_req_t* req);

    // Multi-flight archive: one bincom session, N IGC files streamed back as
    // multipart/mixed. The session stays held afterwards (like a single
    // download), so the one MSG_EXIT and FLARM reboot come when the owner
    // page closes it, not between the last file and the end of the response.
    // Progress is broadcast over the /ws `archive` topic.
    static esp_err_t archive_download_handler(httpd_req_t* req);

    // FLARM config
    static esp_err_t capabilities_handler(httpd_req_t* req);
    static esp_err_t flarm_settings_get_handler(httpd_req_t* req);
    static esp_err_t flarm_settings_post_handler(httpd_req_t* req);
    static esp_err_t declaration_handler(httpd_req_t* req);
    // GET /api/declaration — multi-line $PFLAC,R,TASK readback. Returns
    // {ok:true, name, waypoints:[{name, lat, lon}, ...]} on success;
    // {ok:false, status, error?} on busy/empty/timeout/error/send_failed.
    static esp_err_t declaration_get_handler(httpd_req_t* req);

    // GET /api/flarm/backup  — full snapshot of known-keys (values + metadata).
    // POST /api/flarm/restore — replay the {key: value} map onto the FLARM,
    // skipping unknown or read-only keys. Returns per-key ok/error.
    static esp_err_t flarm_backup_handler(httpd_req_t* req);
    static esp_err_t flarm_restore_handler(httpd_req_t* req);

    // POST /api/flarm/wipe  body: {"target":"logs"|"obst"|"all"}
    // Fires the destructive PFLAC command corresponding to the target:
    //   "logs" → CLEARLOGS  (PowerFLARM only)  — IGC logs only
    //   "obst" → CLEAROBST  (PowerFLARM only)  — obstacle DB only
    //   "all"  → CLEARMEM   (Classic FLARM)    — combined wipe + reboot
    // Spec timeout up to 30 s for progress sentences. CLEARMEM additionally
    // reboots the FLARM at the end; the router's existing post-bincom boot
    // recovery handles the silent window. UI must already have the user's
    // double-confirm — handler does no extra prompting.
    static esp_err_t flarm_wipe_handler(httpd_req_t* req);

    // Navigation target (LX160 "go-to waypoint" relay — Phase W9 follow-on)
    static esp_err_t nav_target_handler(httpd_req_t* req);
    // Nav source / override: GET returns {source, force_bridge}; POST
    // toggles the force_bridge pilot lock (body: {force_bridge:bool}).
    static esp_err_t nav_source_handler(httpd_req_t* req);

    // Called with caps_mutex_ held. Walks the pflac_known_keys() table,
    // probes each, rebuilds caps_json_, resets caps_expires_us_, and
    // persists the result to NVS keyed by SER+SWVER.
    void refresh_capabilities_locked();

    // Cold-boot fast path: if NVS holds a previously-saved caps_json and the
    // device's SER+SWVER still match, hydrate caps_json_ + caps_expires_us_
    // and return true so the caller can skip the ~10 s full probe. Caller
    // must hold caps_mutex_.
    bool try_hydrate_caps_from_nvs_locked();

    // Roster / library
    static esp_err_t pilots_handler(httpd_req_t* req);
    static esp_err_t pilots_export_handler(httpd_req_t* req);
    static esp_err_t sd_pilots_handler(httpd_req_t* req);
    static esp_err_t aircraft_handler(httpd_req_t* req);

    // Task library + recent-task slot (Phase 6d)
    static esp_err_t tasks_handler(httpd_req_t* req);          // GET / PUT
    static esp_err_t tasks_export_handler(httpd_req_t* req);   // GET / POST (?sd=1)
    static esp_err_t sd_tasks_handler(httpd_req_t* req);       // GET
    static esp_err_t recent_task_handler(httpd_req_t* req);    // GET / DELETE
    static esp_err_t waypoints_handler(httpd_req_t* req);
    static esp_err_t waypoints_preview_handler(httpd_req_t* req);
    static esp_err_t waypoints_import_handler(httpd_req_t* req);
    static esp_err_t waypoints_export_handler(httpd_req_t* req);
    static esp_err_t sd_waypoints_handler(httpd_req_t* req);

    // Device-local config + recovery
    static esp_err_t config_handler(httpd_req_t* req);
    // GET /api/ports — V3 three-port config snapshot (FLARM + INSTR1 + INSTR2)
    // rendered from the process-wide port_config::live_ports() via
    // port_config::to_api_json. link_live[0] reflects the live FLARM link mode;
    // the instrument ports report false until per-port link-live plumbing lands.
    static esp_err_t ports_get_handler(httpd_req_t* req);
    static esp_err_t recover_handler(httpd_req_t* req);

    // SD card status + file list/download/delete (routes only register when
    // the handler decides to respond; when CONFIG_CFB_SD_ENABLE=n the
    // endpoints exist but always return 503 Service Unavailable).
    static esp_err_t sd_status_handler(httpd_req_t* req);
    static esp_err_t sd_igc_list_handler(httpd_req_t* req);
    static esp_err_t sd_igc_item_handler(httpd_req_t* req);  // GET + DELETE
    static esp_err_t sd_format_handler(httpd_req_t* req);    // destructive — async
    // OGN-DDB blob (ddb.json) at /sdcard/ddb.json. Streamed in/out so the
    // ESP32 never holds the full ~2 MB file in RAM; the portal parses it
    // browser-side and looks up FLARM IDs locally.
    static esp_err_t sd_ddb_handler(httpd_req_t* req);
    static esp_err_t sd_ddb_status_handler(httpd_req_t* req);
    // POST /api/sd/ddb — re-scan the DDB directory and clear the
    // bridge-side resolution cache. Hit this after upload/delete so
    // the user doesn't need to reboot the bridge to apply the change.
    static esp_err_t sd_ddb_reload_handler(httpd_req_t* req);

    // OTA — stream a new firmware image into ota_1 (or ota_0 if running
    // from ota_1), set it as the boot partition, reboot.
    static esp_err_t firmware_info_handler(httpd_req_t* req);
    static esp_err_t firmware_upload_handler(httpd_req_t* req);

    // SD-card OTA — drop a .bin in /sdcard/firmware/ and flash it on demand
    // (sd_flash) or list the candidates (sd_list). Boot-time auto-flash is
    // handled in app_main via firmware_ota::scan_and_flash_on_boot().
    static esp_err_t firmware_sd_list_handler(httpd_req_t* req);
    static esp_err_t firmware_sd_flash_handler(httpd_req_t* req);

    // Captive portal — phone-OS connectivity probes + everything-else
    // redirector so any unknown URL pops the portal page.
    static esp_err_t captive_probe_handler(httpd_req_t* req);
    static esp_err_t captive_redirect_handler(httpd_req_t* req);
    // Windows NCSI: answer with the exact body Microsoft's probe expects so
    // Windows decides "internet is fine" and skips the captive-portal popup
    // (which on Win10/11 launches Edge to msn.com?ocid=wispr&pc=u477).
    static esp_err_t windows_probe_handler(httpd_req_t* req);

    // Portal session close — explicit teardown of a held bincom session.
    // Pairs with the session-aware browse flow on /api/flights and
    // /api/flights/<idx>, which keep the session open (hold_ms=5 min) until
    // the portal calls this (or the watchdog times out).
    static esp_err_t session_close_handler(httpd_req_t* req);

    // RF test mode (routes_rf.cpp): live RSSI + dropouts, counter reset, and
    // the dummy NMEA stream toggle.
    static esp_err_t rf_handler(httpd_req_t* req);
    static esp_err_t rf_reset_handler(httpd_req_t* req);
    static esp_err_t rf_stream_handler(httpd_req_t* req);

    // Bincom session ownership (bench 2026-11-11, finding 14). Each portal page
    // sends ?page=<id> on the requests that open or use the held session; the
    // last such id owns it. POST /api/session/close?page=<id> from any other
    // page is ignored, so a hidden tab's leave timer or pagehide beacon no
    // longer ends a session another page is using (which restarts a Classic
    // FLARM). A close without ?page= (the explicit button) always closes.
    void        claim_session(httpd_req_t* req);
    bool        may_close_session(httpd_req_t* req);
    std::mutex  owner_mu_;
    std::string session_owner_;

    session_manager::SessionManager& mgr_;
    tcp_nmea::TcpServer&             tcp_;     // FLARM port :2000
    tcp_nmea::TcpServer&             tcp_lx_;  // LX port :4000
    tcp_nmea::TcpServer*             tcp_instr2_ = nullptr;
    router::Router&                  router_;
    telemetry::Telemetry&            tel_;
    rmb_arbiter::Arbiter&            arb_;
    httpd_handle_t                   server_ = nullptr;

    // Capability cache: shared across all /api/flarm/capabilities callers.
    // Populated lazily on first request. Mutex serialises cache refreshes.
    // Separately, flarm_write_mutex_ makes multi-line operations (declaration
    // uploads) atomic w.r.t. concurrent POST /api/flarm/settings callers.
    SemaphoreHandle_t caps_mutex_        = nullptr;
    SemaphoreHandle_t flarm_write_mutex_ = nullptr;
    std::string       caps_json_;
    std::int64_t      caps_expires_us_   = 0;
    // caps_json_ holds values from a probe that reached the FLARM (or from a
    // matching NVS cache). A later blanket-failed probe then keeps them.
    bool              caps_good_         = false;

    // Per-key probe timeout. 500 ms was too tight on PowerMouse where the
    // bus is chatty (PFLAA/PFLAU bursts every second), causing supported
    // keys (PILOT, GLIDERID, CLEARLOGS, CLEAROBST, CLEARMEM, …) to time
    // out and be cached as "unsupported" — which then greys out the
    // declaration form and maintenance buttons even though the FLARM
    // would happily answer. 1500 ms gives the response time to clear the
    // bus. Cold-boot probe runs 33 keys ≈ 23 s worst-case, but the
    // result is persisted to NVS keyed by SER+SWVER so subsequent boots
    // hydrate the cache for free.
    static constexpr int CAPS_PROBE_TIMEOUT_MS = 1500;
    static constexpr int SETTINGS_TIMEOUT_MS  = 1500;
};

}  // namespace http_api
