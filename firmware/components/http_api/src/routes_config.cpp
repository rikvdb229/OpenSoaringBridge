#include "http_api/server.hpp"

#include "internal.hpp"

#include <array>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

#include <cJSON.h>
#include <esp_app_desc.h>
#include <esp_log.h>
#include <esp_timer.h>

#include "ble_nmea/server.hpp"
#include "board_ui/board_ui.hpp"
#include "charge_port/charge_port.hpp"
#include "config_store/config_store.hpp"
#include "port_config/port_config.hpp"
#include "session_manager/manager.hpp"
#include "tcp_nmea/server.hpp"
#include "telemetry/live_state.hpp"
#include "telemetry/nav.hpp"
#include "wifi_ap/ap.hpp"

namespace http_api {

using namespace http_api::detail;

// GET  /api/config — snapshot of device-local config the Device view shows.
//                    All runtime state, nothing secret (never expose the AP
//                    password). No PFLAC round-trips here — this endpoint
//                    has to stay fast (polled on every Device-view open).
// POST /api/config — validated, staged into a PendingConfig and written
//                    atomically. Reboots to apply, unless the body only
//                    carried charge.enabled (applied live).
esp_err_t HttpApi::config_handler(httpd_req_t* req) {
    auto* self = api_from(req);
    if (req->method == HTTP_GET) {
        const esp_app_desc_t* desc = esp_app_get_description();
        int baud_flarm = 0, baud_instr = 0;
        config_store::load_baud_flarm(baud_flarm);  // best-effort; 0 = unstored
        config_store::load_baud_instr(baud_instr);
        const auto tgt = telemetry::get_target();
        const auto& s  = self->tel_.state();

        std::string out;
        out.reserve(768);
        out.append(R"({"wifi":{"ssid":)");
        append_json_string(out, wifi_ap::current_ssid());
        // The unit's own password: what a factory reset or the recovery
        // button returns to. Shown on the Wi-Fi page so the owner can print
        // the unit's label. Only someone already on this network sees it, and
        // it only becomes the network password again after a reset at the unit.
        if (std::string unit_pass; config_store::unit_password(unit_pass)) {
            out.append(R"(,"unit_pass":)");
            append_json_string(out, unit_pass);
        }
        // The unit's own network name, for the label: a name set in the portal
        // is gone again after a factory reset or the recovery button.
        out.append(R"(,"unit_ssid":)");
        append_json_string(out, wifi_ap::default_ssid());
        char buf[160];
        std::snprintf(buf, sizeof(buf),
                      R"(,"clients":%u},)",
                      wifi_ap::current_clients());
        out.append(buf);

        // Ports come from the live array, which boot fills with what each
        // listener bound. Live client counts come from each TcpServer.
        const auto ports = port_config::snapshot();
        const int tcp_flarm_port = port_config::resolve_tcp_port(0, ports[0].tcp_port, 0);
        const int tcp_lx_port    = port_config::resolve_tcp_port(1, ports[1].tcp_port, 0);
        std::snprintf(buf, sizeof(buf),
                      R"("tcp":{"port_flarm":%d,"clients_flarm":%u,"port_lx":%d,"clients_lx":%u},)",
                      tcp_flarm_port,
                      static_cast<unsigned>(self->tcp_.connected_clients()),
                      tcp_lx_port,
                      static_cast<unsigned>(self->tcp_lx_.connected_clients()));
        out.append(buf);

        // baud_* == 0 means "unstored — the bridge is using its compiled
        // default". The Device view surfaces the saved value only; UI's own
        // compiled defaults remain the placeholder.
        std::snprintf(buf, sizeof(buf),
                      R"("uart":{"baud_flarm":%d,"baud_instr":%d},)",
                      baud_flarm, baud_instr);
        out.append(buf);

        // enabled / include_lx are the stored settings (applied at boot), so
        // the Bluetooth card shows what the next boot will do.
        bool ble_enabled = true, ble_include_lx = false;
        config_store::load_ble_enabled(ble_enabled);        // absent = on
        config_store::load_ble_include_lx(ble_include_lx);  // absent = off
        out.append(R"("ble":{"name":)");
        append_json_string(out, std::string_view(ble_nmea::device_name()));
        std::snprintf(buf, sizeof(buf),
                      R"(,"addr":"%s","connections":%u,"enabled":%s,"include_lx":%s},)",
                      ble_nmea::device_address(),
                      ble_nmea::active_connections(),
                      ble_enabled ? "true" : "false",
                      ble_include_lx ? "true" : "false");
        out.append(buf);

        out.append(R"("firmware":{"version":)");
        append_json_string(out, desc ? std::string_view(desc->version) : "");
        out.append(R"(,"compile_time":)");
        if (desc) {
            std::string ct(desc->date);
            ct.append(" ");
            ct.append(desc->time);
            append_json_string(out, ct);
        } else {
            out.append(R"("")");
        }
        std::snprintf(buf, sizeof(buf), R"(,"uptime_s":%lld},)",
                      static_cast<long long>(esp_timer_get_time() / 1000000LL));
        out.append(buf);

        out.append(R"("flarm":{"hw":)");
        append_json_string(out, s.hw_version);
        out.append(R"(,"sw":)");
        append_json_string(out, s.sw_version);
        std::snprintf(buf, sizeof(buf), R"(,"hw_major":%d},)", s.hw_major);
        out.append(buf);

        // USB-A charge port: the persisted user setting, plus whether this
        // board can switch it at all (V3.2 rev d EN line).
        const auto chg = charge_port::status();
        std::snprintf(buf, sizeof(buf),
                      R"("charge":{"control":%s,"enabled":%s},)",
                      chg.control ? "true" : "false",
                      chg.user_enabled ? "true" : "false");
        out.append(buf);

        static constexpr const char* kLedModes[] = {"on", "dim", "off"};
        std::snprintf(buf, sizeof(buf), R"("leds":{"mode":"%s"},)",
                      kLedModes[static_cast<int>(board_ui::led_mode()) % 3]);
        out.append(buf);

        out.append(R"("nav_target":{"name":)");
        append_json_string(out, tgt.name);
        std::snprintf(buf, sizeof(buf),
                      R"(,"lat":%.6f,"lon":%.6f,"active":%s}})",
                      tgt.lat_deg, tgt.lon_deg,
                      tgt.active ? "true" : "false");
        out.append(buf);

        httpd_resp_set_type(req, CT_JSON);
        return httpd_resp_send(req, out.data(), static_cast<ssize_t>(out.size()));
    }

    const auto raw = read_body(req, 2048);
    if (raw.empty()) return send_json_error(req, "400 Bad Request", "empty or oversized body");
    cJSON* root = cJSON_ParseWithLength(raw.data(), raw.size());
    if (!root || !cJSON_IsObject(root)) {
        if (root) cJSON_Delete(root);
        return send_json_error(req, "400 Bad Request", "body must be JSON object");
    }
    // Validate everything up-front and stage into a PendingConfig. Nothing
    // hits NVS until apply_pending() — partial bodies can't leave the
    // namespace half-written even if validation fails on a later field.
    config_store::PendingConfig pending;
    auto fail = [&](const char* msg) {
        cJSON_Delete(root);
        return send_json_error(req, "400 Bad Request", msg);
    };
    for (const char* section : {"wifi", "tcp", "uart", "ble", "charge", "leds"}) {
        const cJSON* s = cJSON_GetObjectItemCaseSensitive(root, section);
        if (s && !cJSON_IsObject(s)) return fail("config section must be an object");
    }
    if (const cJSON* s = cJSON_GetObjectItemCaseSensitive(root, "ports"); s && !cJSON_IsArray(s)) {
        return fail("ports must be an array");
    }
    if (auto* w = cJSON_GetObjectItemCaseSensitive(root, "wifi"); w && cJSON_IsObject(w)) {
        if (auto* sj = cJSON_GetObjectItemCaseSensitive(w, "ssid");
                sj && cJSON_IsString(sj) && sj->valuestring) {
            std::string ssid = sj->valuestring;
            if (ssid.empty() || ssid.size() > 32) {
                return fail("wifi.ssid must be 1..32 chars");
            }
            pending.wifi_ssid = std::move(ssid);
        }
        if (auto* pj = cJSON_GetObjectItemCaseSensitive(w, "password");
                pj && cJSON_IsString(pj) && pj->valuestring) {
            std::string pass = pj->valuestring;
            if (!pass.empty() && (pass.size() < 8 || pass.size() > 63)) {
                return fail("wifi.password must be empty or 8..63 chars");
            }
            pending.wifi_pass = std::move(pass);
        }
    }
    if (auto* t = cJSON_GetObjectItemCaseSensitive(root, "tcp"); t && cJSON_IsObject(t)) {
        if (auto* pj = cJSON_GetObjectItemCaseSensitive(t, "port_flarm"); pj && cJSON_IsNumber(pj)) {
            const int p = pj->valueint;
            if (p < 1 || p > 65535) return fail("tcp.port_flarm out of range");
            pending.tcp_port_flarm = p;
        }
        if (auto* pj = cJSON_GetObjectItemCaseSensitive(t, "port_lx"); pj && cJSON_IsNumber(pj)) {
            const int p = pj->valueint;
            if (p < 1 || p > 65535) return fail("tcp.port_lx out of range");
            pending.tcp_port_lx = p;
        }
        if (pending.tcp_port_flarm && pending.tcp_port_lx
                && *pending.tcp_port_flarm == *pending.tcp_port_lx) {
            return fail("tcp.port_flarm and tcp.port_lx must differ");
        }
    }
    // Same allowed baud set the ports[] block reuses below.
    auto valid_baud = [](int b) {
        return b == 4800 || b == 9600 || b == 19200 || b == 38400
            || b == 57600 || b == 115200;
    };
    if (auto* u = cJSON_GetObjectItemCaseSensitive(root, "uart"); u && cJSON_IsObject(u)) {
        if (auto* bj = cJSON_GetObjectItemCaseSensitive(u, "baud_instr");
                bj && cJSON_IsNumber(bj)) {
            const int b = bj->valueint;
            if (!valid_baud(b)) return fail("uart.baud_instr invalid");
            pending.baud_instr = b;
        }
        if (auto* bj = cJSON_GetObjectItemCaseSensitive(u, "baud_flarm");
                bj && cJSON_IsNumber(bj)) {
            const int b = bj->valueint;
            if (!valid_baud(b)) return fail("uart.baud_flarm invalid");
            pending.baud_flarm = b;
        }
    }

    // Bluetooth radio + LX passthrough. Both are read at boot only.
    if (auto* b = cJSON_GetObjectItemCaseSensitive(root, "ble"); b && cJSON_IsObject(b)) {
        if (auto* ej = cJSON_GetObjectItemCaseSensitive(b, "enabled"); ej) {
            if (!cJSON_IsBool(ej)) return fail("ble.enabled must be a boolean");
            pending.ble_enabled = cJSON_IsTrue(ej);
        }
        if (auto* ij = cJSON_GetObjectItemCaseSensitive(b, "include_lx"); ij) {
            if (!cJSON_IsBool(ij)) return fail("ble.include_lx must be a boolean");
            pending.ble_include_lx = cJSON_IsTrue(ij);
        }
    }

    // USB-A charge port on/off. Accepted on every board (it is just stored
    // where there is no EN line) and the only field that applies live.
    if (auto* c = cJSON_GetObjectItemCaseSensitive(root, "charge"); c && cJSON_IsObject(c)) {
        if (auto* ej = cJSON_GetObjectItemCaseSensitive(c, "enabled"); ej) {
            if (!cJSON_IsBool(ej)) return fail("charge.enabled must be a boolean");
            pending.charge_enabled = cJSON_IsTrue(ej);
        }
    }

    // Status / WiFi LED brightness: {"leds":{"mode":"on"|"dim"|"off"}}.
    // Applied live, no reboot.
    if (auto* l = cJSON_GetObjectItemCaseSensitive(root, "leds"); l && cJSON_IsObject(l)) {
        if (auto* mj = cJSON_GetObjectItemCaseSensitive(l, "mode"); mj) {
            const char* m = cJSON_IsString(mj) ? mj->valuestring : nullptr;
            if (m && std::strcmp(m, "on") == 0)       pending.led_mode = 0;
            else if (m && std::strcmp(m, "dim") == 0) pending.led_mode = 1;
            else if (m && std::strcmp(m, "off") == 0) pending.led_mode = 2;
            else return fail("leds.mode must be \"on\", \"dim\" or \"off\"");
        }
    }

    // V3 three-port config. "ports" is an array of up to 3 objects. The
    // target port is identified by ARRAY POSITION (0=FLARM, 1=INSTR1/P2,
    // 2=INSTR2/P3) to match the GET /api/ports order; an optional "index"
    // field, if present, must agree with the position (a guard against the
    // client reordering and silently writing the wrong port).
    //
    // We START FROM THE LIVE ARRAY and apply only the supplied fields per
    // port, so unspecified fields and the runtime-only detected_family /
    // detected_id are preserved (those are NOT client-settable — any such
    // keys in the body are ignored). FLARM (index 0) is restricted: its role
    // is fixed and it never forwards waypoints, so "role" and
    // "forward_waypoint" on port 0 are silently ignored (no error) for
    // robustness; all other fields (baud, filter, auto_detect) apply.
    if (auto* pa = cJSON_GetObjectItemCaseSensitive(root, "ports");
            pa && cJSON_IsArray(pa)) {
        const int n = cJSON_GetArraySize(pa);
        if (n > 3) return fail("ports must have at most 3 entries");
        port_config::PortArray staged = port_config::snapshot();
        for (int i = 0; i < n; ++i) {
            cJSON* po = cJSON_GetArrayItem(pa, i);
            if (!po || !cJSON_IsObject(po)) return fail("ports[] entry must be an object");

            // Optional explicit index must match array position if present.
            if (auto* ij = cJSON_GetObjectItemCaseSensitive(po, "index");
                    ij && cJSON_IsNumber(ij)) {
                if (ij->valueint != i) return fail("ports[].index must equal array position");
            }
            const bool is_flarm = (i == 0);
            port_config::PortConfig& p = staged[static_cast<std::size_t>(i)];

            if (auto* rj = cJSON_GetObjectItemCaseSensitive(po, "role");
                    rj && cJSON_IsNumber(rj)) {
                const int r = rj->valueint;
                if (r < 0 || r > 4) return fail("ports[].role out of range (0..4)");
                if (!is_flarm) p.role = static_cast<std::uint8_t>(r);  // FLARM role fixed — ignore
            }
            if (auto* fj = cJSON_GetObjectItemCaseSensitive(po, "filter");
                    fj && cJSON_IsNumber(fj)) {
                const int f = fj->valueint;
                if (f < 0 || f > 5) return fail("ports[].filter out of range (0..5)");
                p.filter_mode = static_cast<std::uint8_t>(f);
            }
            // pass: the sentence classes for filter 5 (Custom), as the
            // port_config::kPass* user bits. Stored whatever the filter is, so
            // a pilot's list survives a visit to a preset and back.
            if (auto* pj = cJSON_GetObjectItemCaseSensitive(po, "pass");
                    pj && cJSON_IsNumber(pj)) {
                const int m = pj->valueint;
                if (m < 0 || (m & ~static_cast<int>(port_config::kPassUserBits)) != 0)
                    return fail("ports[].pass has unknown bits");
                p.pass_mask = static_cast<std::uint16_t>(m);
            }
            if (auto* bj = cJSON_GetObjectItemCaseSensitive(po, "baud");
                    bj && cJSON_IsNumber(bj)) {
                const int b = bj->valueint;
                if (!valid_baud(b)) return fail("ports[].baud invalid");
                p.baud_rate = static_cast<std::uint32_t>(b);
            }
            if (auto* fw = cJSON_GetObjectItemCaseSensitive(po, "forward_waypoint");
                    fw && cJSON_IsBool(fw)) {
                if (!is_flarm) p.forward_waypoint = cJSON_IsTrue(fw);  // FLARM never forwards — ignore
            }
            if (auto* ad = cJSON_GetObjectItemCaseSensitive(po, "auto_detect");
                    ad && cJSON_IsBool(ad)) {
                p.auto_detect_enabled = cJSON_IsTrue(ad);
            }
            // tcp_port: 0 = "use role default"; any non-zero value must be one
            // of XCSoar's selectable preset ports. Range-check before the
            // uint16 cast so a huge value can't alias onto a valid preset.
            if (auto* tp = cJSON_GetObjectItemCaseSensitive(po, "tcp_port");
                    tp && cJSON_IsNumber(tp)) {
                const int tcp = tp->valueint;
                if (tcp < 0 || tcp > 65535)
                    return fail("ports[].tcp_port out of range");
                if (tcp != 0 && !port_config::is_valid_tcp_port(
                                    static_cast<std::uint16_t>(tcp)))
                    return fail("ports[].tcp_port not an XCSoar preset port");
                p.tcp_port = static_cast<std::uint16_t>(tcp);
            }
            // detected_family / detected_id are runtime-only; ignore if present.
        }
        // No two ports may listen on the same TCP port (resolved value:
        // explicit, or the role default when 0) — they can't both bind it.
        std::uint16_t resolved[3];
        for (std::size_t i = 0; i < staged.size(); ++i)
            resolved[i] = staged[i].tcp_port != 0
                              ? staged[i].tcp_port
                              : port_config::default_tcp_port(i);
        for (std::size_t i = 0; i < staged.size(); ++i)
            for (std::size_t j = i + 1; j < staged.size(); ++j)
                if (resolved[i] == resolved[j])
                    return fail("ports[].tcp_port duplicated across ports");
        // Apply with nothing changed must not write flash or reboot (bench
        // 2026-11-11: every Apply said "Saved 1 field · rebooting"). Compare
        // only the client-settable fields; detected_* are runtime-only.
        const port_config::PortArray live = port_config::snapshot();
        bool changed = false;
        for (std::size_t i = 0; i < staged.size(); ++i) {
            const auto& a = staged[i];
            const auto& b = live[i];
            changed |= a.baud_rate != b.baud_rate || a.tcp_port != b.tcp_port
                    || a.filter_mode != b.filter_mode || a.role != b.role
                    || a.pass_mask != b.pass_mask
                    || a.auto_detect_enabled != b.auto_detect_enabled
                    || a.forward_waypoint != b.forward_waypoint;
        }
        if (changed) pending.ports = staged;
    }
    cJSON_Delete(root);

    const int fields = (pending.wifi_ssid      ? 1 : 0)
                     + (pending.wifi_pass      ? 1 : 0)
                     + (pending.tcp_port_flarm ? 1 : 0)
                     + (pending.tcp_port_lx    ? 1 : 0)
                     + (pending.baud_flarm     ? 1 : 0)
                     + (pending.baud_instr     ? 1 : 0)
                     + (pending.ports          ? 1 : 0)
                     + (pending.charge_enabled ? 1 : 0)
                     + (pending.ble_enabled    ? 1 : 0)
                     + (pending.ble_include_lx ? 1 : 0)
                     + (pending.led_mode       ? 1 : 0);
    // Everything except the charge and LED settings is applied at boot.
    const int live_fields = (pending.charge_enabled ? 1 : 0) + (pending.led_mode ? 1 : 0);
    const bool needs_reboot = fields > live_fields;

    if (fields == 0) {
        httpd_resp_set_type(req, CT_JSON);
        return httpd_resp_sendstr(req,
            R"({"ok":true,"persisted":false,"fields_written":0,"reboot_in_s":0})");
    }

    // Atomic write: one nvs_open + N nvs_set_* + one nvs_commit. A power
    // loss before commit leaves NVS untouched; after commit, every field
    // is visible. Failure here means none of the fields landed.
    if (!config_store::apply_pending(pending)) {
        return send_json_error(req, "500 Internal Server Error",
                               "config store rejected pending writes");
    }

    // Reflect a successful ports[] write into the process-wide live array so
    // GET /api/ports shows the new values immediately (the reboot below applies
    // them to the UARTs; the live array keeps the API consistent in between).
    // Only on success — a failed apply_pending leaves both NVS and live state
    // untouched.
    if (pending.ports) {
        port_config::update(*pending.ports);
    }
    if (pending.charge_enabled) {
        charge_port::set_user_enabled(*pending.charge_enabled);
    }
    if (pending.led_mode) {
        board_ui::set_led_mode(static_cast<board_ui::LedMode>(*pending.led_mode));
    }

    char body[192];
    std::snprintf(body, sizeof(body),
                  R"({"ok":true,"persisted":true,"fields_written":%d,"reboot_in_s":%d})",
                  fields, needs_reboot ? 2 : 0);
    httpd_resp_set_type(req, CT_JSON);
    httpd_resp_sendstr(req, body);

    if (!needs_reboot) {
        ESP_LOGI(TAG, "config saved (%d fields, atomic) — applied live", fields);
        return ESP_OK;
    }
    ESP_LOGW(TAG, "config saved (%d fields, atomic) — rebooting in 2 s", fields);
    schedule_reboot(2000, "cfg_reboot");
    return ESP_OK;
}

// GET /api/ports — V3 three-port config snapshot. Reads the process-wide
// live array via port_config::snapshot() (a mutex-guarded copy; the array is
// loaded from NVS at boot and updated on a successful POST /api/config ports[]
// write) and renders it via port_config::to_api_json. Order is [0]=FLARM,
// [1]=INSTR1(P2), [2]=INSTR2(P3).
esp_err_t HttpApi::ports_get_handler(httpd_req_t* req) {
    auto* self = api_from(req);

    // link_live: best-effort. Index 0 (FLARM) maps to the live FLARM link
    // mode — Bincom or Nmea means data is flowing now; Offline means the
    // FLARM has been silent (>3 s) on UART1. INSTR1/INSTR2 (V3β.2) use the
    // router's per-port last-RX-activity timestamp with the same 3 s window.
    const std::int64_t now_us = esp_timer_get_time();
    const bool bincom = self->mgr_.download_session_active();
    const auto link   = self->tel_.classify_link(now_us, bincom);
    const bool flarm_live = (link != telemetry::LinkMode::Offline);
    constexpr std::int64_t kInstrFreshUs = 3'000'000;  // 3 s, matches FLARM
    const std::int64_t i1 = self->router_.last_instr_rx_us(1);
    const std::int64_t i2 = self->router_.last_instr_rx_us(2);
    const bool instr1_live = i1 > 0 && (now_us - i1) < kInstrFreshUs;
    const bool instr2_live = i2 > 0 && (now_us - i2) < kInstrFreshUs;
    const std::array<bool, 3> link_live{flarm_live, instr1_live, instr2_live};

    const std::string out =
        port_config::to_api_json(port_config::snapshot(), link_live);
    httpd_resp_set_type(req, CT_JSON);
    return httpd_resp_send(req, out.data(), static_cast<ssize_t>(out.size()));
}

}  // namespace http_api
