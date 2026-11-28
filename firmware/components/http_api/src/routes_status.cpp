#include "http_api/server.hpp"

#include "internal.hpp"

#include <cstdio>
#include <cstdint>

#include <esp_app_desc.h>
#include <esp_core_dump.h>
#include <esp_system.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>

#include "rmb_arbiter/arbiter.hpp"
#include "router/router.hpp"
#include "session_manager/manager.hpp"
#include "tcp_nmea/server.hpp"
#include "ble_nmea/server.hpp"
#include "charge_port/charge_port.hpp"
#include "telemetry/live_state.hpp"
#include "telemetry/nav.hpp"
#include "wifi_ap/ap.hpp"

namespace http_api {

using namespace http_api::detail;

// ---- Static HTML ----------------------------------------------------------

esp_err_t HttpApi::root_handler(httpd_req_t* req) {
    httpd_resp_set_type(req, CT_HTML);
    // The HTML is embedded in the firmware binary, so it changes only on
    // OTA / flash — never benefit from caching across versions, and a
    // pilot reloading after a fresh flash MUST see the new portal.
    // Mobile Safari heuristically caches a Cache-Control-less response
    // for tens of minutes; force revalidation every load.
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache, no-store, must-revalidate");
    // Bundle is gzipped at build time (CMakeLists.txt + tools/bundle_portal.py).
    // Browser unzips transparently; saves ~234 KB per cold portal load over
    // the AP link and ~234 KB of OTA flash slot. ~28% of raw size.
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    const std::size_t len = static_cast<std::size_t>(index_html_gz_end - index_html_gz_start);
    return httpd_resp_send(req, index_html_gz_start, static_cast<ssize_t>(len));
}

// ---- /api/status ----------------------------------------------------------

namespace {

const char* reset_reason_name(esp_reset_reason_t r) {
    switch (r) {
        case ESP_RST_POWERON:  return "power_on";
        case ESP_RST_EXT:      return "external_pin";
        case ESP_RST_SW:       return "software";
        case ESP_RST_PANIC:    return "panic";
        case ESP_RST_INT_WDT:  return "interrupt_watchdog";
        case ESP_RST_TASK_WDT: return "task_watchdog";
        case ESP_RST_WDT:      return "watchdog";
        case ESP_RST_DEEPSLEEP: return "deep_sleep";
        case ESP_RST_BROWNOUT: return "brownout";
        case ESP_RST_SDIO:     return "sdio";
        case ESP_RST_USB:      return "usb";
        case ESP_RST_JTAG:     return "jtag";
        default:               return "unknown";
    }
}

}  // namespace

esp_err_t HttpApi::status_handler(httpd_req_t* req) {
    auto* self = api_from(req);
    const std::int64_t now_us   = esp_timer_get_time();
    const long long    uptime_s = now_us / 1000000LL;
    const bool         bincom   = self->mgr_.download_session_active();
    const auto         link     = self->tel_.classify_link(now_us, bincom);
    const char*        link_str =
        link == telemetry::LinkMode::Bincom  ? "BINCOM" :
        link == telemetry::LinkMode::Nmea    ? "NMEA"   : "OFFLINE";

    // A position that stopped arriving is reported as no fix, not as the last
    // one for ever (bench 2026-11-23: a fix and 8 satellites shown all through
    // a download session).
    const auto s = telemetry::drop_stale_fix(self->tel_.state(), esp_timer_get_time());
    const esp_app_desc_t* desc = esp_app_get_description();
    const char* ver = (desc && desc->version[0]) ? desc->version : "unknown";
    const auto rmb_pick = self->arb_.pick(now_us);
    const char* rmb_src = rmb_arbiter::source_name(rmb_pick.source);
    const bool  force_bridge = self->arb_.force_bridge();
    const auto chg = charge_port::status();
    const std::string chg_json = charge_port::to_json(chg);
    // Task stacks and lwIP come from internal RAM, so that is the figure that
    // runs out first.
    const unsigned mem_int_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    const unsigned mem_int_min  = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL);
    const unsigned mem_int_big  = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    const unsigned mem_ext_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    // Reads and checksums the whole dump, so once per boot, not per poll.
    static const bool crash_stored = esp_core_dump_image_check() == ESP_OK;
    // Apps per port (TCP clients on FLARM / INSTR1 / INSTR2) and whether a
    // Bluetooth app has subscribed to the NMEA notifications. Portal Status page.
    const unsigned apps_f  = static_cast<unsigned>(self->tcp_.connected_clients());
    const unsigned apps_i1 = static_cast<unsigned>(self->tcp_lx_.connected_clients());
    const unsigned apps_i2 = self->tcp_instr2_
        ? static_cast<unsigned>(self->tcp_instr2_->connected_clients()) : 0u;
    const bool     apps_ble = ble_nmea::subscribed();
    // Instrument ports that had to drop lines because their wire was full:
    // total since boot and seconds since the last drop (-1 = never).
    const auto tx1 = self->router_.instr_tx_stats(1);
    const auto tx2 = self->router_.instr_tx_stats(2);
    const auto drop_age_s = [now_us](const router::Router::InstrTxStats& t) -> long long {
        return t.last_drop_us == 0 ? -1LL : (now_us - t.last_drop_us) / 1000000LL;
    };
    char body[1472];
    std::snprintf(body, sizeof(body),
        R"({"uptime_s":%lld,"tcp_clients":%u,"wifi_clients":%u,"bincom_active":%s,)"
        R"("version":"%s","link":"%s",)"
        R"("nmea_lines":%llu,"last_line_age_ms":%lld,)"
        R"("gps":{"fix":%d,"sats":%d,"hdop":%.2f,"lat":%.6f,"lon":%.6f,"alt_m":%.1f,"track":%.1f,"gs_kt":%.1f},)"
        R"("flarm":{"alarm":%d,"rx":%d,"tx":%d,"power_ok":%d,"baud":%d,"auto":%s,"auto_changed":%s},)"
        R"("charge_fault":%s,"charge":%s,)"
        R"("rmb":{"source":"%s","force_bridge":%s},)"
        R"("flight":{"airborne":%s,"landed":%s,"landed_ago_s":%lld},)"
        R"("apps":{"tcp":[%u,%u,%u],"ble":%s},)"
        R"("instr_tx":[{"dropped":%u,"age_s":%lld},{"dropped":%u,"age_s":%lld}],)"
        R"("mem":{"int_free":%u,"int_min":%u,"int_big":%u,"ext_free":%u},)"
        R"("boot":{"reason":"%s","crash_stored":%s}})",
        uptime_s,
        static_cast<unsigned>(self->tcp_.connected_clients()),
        wifi_ap::current_clients(),
        bincom ? "true" : "false",
        ver, link_str,
        static_cast<unsigned long long>(s.nmea_lines_total),
        s.nmea_lines_total == 0 ? -1LL : (now_us - s.last_line_us) / 1000LL,
        s.gps_fix_quality, s.gps_sats, s.gps_hdop,
        s.lat_deg, s.lon_deg, s.alt_m, s.track_deg, s.gs_knots,
        s.pflau_alarm, s.pflau_rx_count, s.pflau_tx, s.pflau_power_ok,
        s.flarm_baud_active,
        s.flarm_baud_detected ? "true" : "false",
        s.flarm_baud_changed  ? "true" : "false",
        chg.fault ? "true" : "false", chg_json.c_str(),
        rmb_src, force_bridge ? "true" : "false",
        s.airborne ? "true" : "false", s.landed ? "true" : "false",
        s.landed ? (now_us / 1000 - s.landed_ms) / 1000LL : -1LL,
        apps_f, apps_i1, apps_i2, apps_ble ? "true" : "false",
        static_cast<unsigned>(tx1.dropped), drop_age_s(tx1),
        static_cast<unsigned>(tx2.dropped), drop_age_s(tx2),
        mem_int_free, mem_int_min, mem_int_big, mem_ext_free,
        reset_reason_name(esp_reset_reason()),
        crash_stored ? "true" : "false");
    httpd_resp_set_type(req, CT_JSON);
    return httpd_resp_sendstr(req, body);
}

// POST /api/restart — restart the bridge. Refused while a FLARM session is
// held: a restart then leaves a Classic FLARM silent in binary mode until the
// boot recovery sends EXIT a minute later (bench 2026-11-11).
esp_err_t HttpApi::restart_handler(httpd_req_t* req) {
    (void)read_body(req);
    auto* self = api_from(req);
    httpd_resp_set_type(req, CT_JSON);
    if (self->mgr_.session_in_progress()) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, R"({"ok":false,"error":"flarm_session"})");
    }
    httpd_resp_sendstr(req, R"({"ok":true,"reboot_in_s":2})");
    schedule_reboot(2000, "rst_reboot");
    return ESP_OK;
}

}  // namespace http_api
