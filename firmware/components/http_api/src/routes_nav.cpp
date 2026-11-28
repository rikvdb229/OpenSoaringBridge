#include "http_api/server.hpp"

#include "internal.hpp"

#include <cstdio>

#include <cJSON.h>
#include <esp_timer.h>

#include "config_store/config_store.hpp"
#include "rmb_arbiter/arbiter.hpp"
#include "telemetry/nav.hpp"

namespace http_api {

using namespace http_api::detail;

// GET  /api/nav/target -> {name,lat,lon,active}
// POST /api/nav/target body: {name,lat,lon} OR {active:false} to clear
// LX160 (and any slave instrument without a waypoint-select UI) reads
// $GPRMB from UART2 to show bearing/distance to the configured target.
// Values are kept in RAM only for this phase; persistence comes with P6
// config_store.
esp_err_t HttpApi::nav_target_handler(httpd_req_t* req) {
    if (req->method == HTTP_GET) {
        const auto t = telemetry::get_target();
        char body[192];
        std::snprintf(body, sizeof(body),
            R"({"name":"%s","lat":%.6f,"lon":%.6f,"active":%s})",
            t.name.c_str(), t.lat_deg, t.lon_deg,
            t.active ? "true" : "false");
        httpd_resp_set_type(req, CT_JSON);
        return httpd_resp_sendstr(req, body);
    }
    if (req->method != HTTP_POST) {
        return send_json_error(req, "405 Method Not Allowed", "GET or POST");
    }

    const auto body = read_body(req);
    if (body.empty()) return send_json_error(req, "400 Bad Request", "empty body");

    cJSON* root = cJSON_ParseWithLength(body.data(), body.size());
    if (!root || !cJSON_IsObject(root)) {
        if (root) cJSON_Delete(root);
        return send_json_error(req, "400 Bad Request", "body must be JSON object");
    }

    cJSON* active_j = cJSON_GetObjectItemCaseSensitive(root, "active");
    if (active_j && cJSON_IsBool(active_j) && !cJSON_IsTrue(active_j)) {
        const telemetry::NavTarget cleared{};
        telemetry::set_target(cleared);
        config_store::save_nav_target(cleared);
        cJSON_Delete(root);
        return send_json_ok(req);
    }

    cJSON* name_j = cJSON_GetObjectItemCaseSensitive(root, "name");
    cJSON* lat_j  = cJSON_GetObjectItemCaseSensitive(root, "lat");
    cJSON* lon_j  = cJSON_GetObjectItemCaseSensitive(root, "lon");
    if (!name_j || !cJSON_IsString(name_j) || !name_j->valuestring ||
        !lat_j  || !cJSON_IsNumber(lat_j) ||
        !lon_j  || !cJSON_IsNumber(lon_j)) {
        cJSON_Delete(root);
        return send_json_error(req, "400 Bad Request", "need name (string), lat, lon");
    }
    const double lat = lat_j->valuedouble;
    const double lon = lon_j->valuedouble;
    if (lat < -90.0 || lat > 90.0 || lon < -180.0 || lon > 180.0) {
        cJSON_Delete(root);
        return send_json_error(req, "400 Bad Request", "lat/lon out of range");
    }
    telemetry::NavTarget t;
    t.name    = name_j->valuestring;
    t.lat_deg = lat;
    t.lon_deg = lon;
    t.active  = true;
    telemetry::set_target(t);
    // Persist so the target survives reboot. Failure to save is logged but
    // not surfaced — the runtime set above still works for this session.
    config_store::save_nav_target(t);
    cJSON_Delete(root);
    return send_json_ok(req);
}

// GET  /api/nav/source  → {source:"bridge|tcp|ble|none", force_bridge:bool}
// POST /api/nav/source  body: {force_bridge:bool}
esp_err_t HttpApi::nav_source_handler(httpd_req_t* req) {
    auto* self = api_from(req);
    if (req->method == HTTP_GET) {
        const auto pick = self->arb_.pick(esp_timer_get_time());
        char body[128];
        std::snprintf(body, sizeof(body),
                      R"({"source":"%s","force_bridge":%s})",
                      rmb_arbiter::source_name(pick.source),
                      self->arb_.force_bridge() ? "true" : "false");
        httpd_resp_set_type(req, CT_JSON);
        return httpd_resp_sendstr(req, body);
    }
    if (req->method != HTTP_POST) {
        return send_json_error(req, "405 Method Not Allowed", "GET or POST");
    }
    const auto raw = read_body(req);
    if (raw.empty()) return send_json_error(req, "400 Bad Request", "empty body");
    cJSON* root = cJSON_ParseWithLength(raw.data(), raw.size());
    if (!root || !cJSON_IsObject(root)) {
        if (root) cJSON_Delete(root);
        return send_json_error(req, "400 Bad Request", "body must be JSON object");
    }
    cJSON* fj = cJSON_GetObjectItemCaseSensitive(root, "force_bridge");
    if (!cJSON_IsBool(fj)) {
        cJSON_Delete(root);
        return send_json_error(req, "400 Bad Request", "force_bridge must be a boolean");
    }
    self->arb_.set_force_bridge(cJSON_IsTrue(fj));
    cJSON_Delete(root);
    return send_json_ok(req);
}

}  // namespace http_api
