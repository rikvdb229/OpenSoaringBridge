#include "http_api/server.hpp"

#include "internal.hpp"

#include <string>

#include "rf_test/rf_test.hpp"

namespace http_api {

using namespace http_api::detail;

namespace {

esp_err_t send_snapshot(httpd_req_t* req) {
    const std::string body = rf_test::snapshot_json();
    httpd_resp_set_type(req, CT_JSON);
    return httpd_resp_sendstr(req, body.c_str());
}

}  // namespace

// ---- RF test mode ---------------------------------------------------------
// These only touch RAM counters, so they stay on the httpd task: no FLARM I/O,
// nothing to dispatch_async. Live updates go over the `rf` WebSocket topic.

esp_err_t HttpApi::rf_handler(httpd_req_t* req) {
    return send_snapshot(req);
}

esp_err_t HttpApi::rf_reset_handler(httpd_req_t* req) {
    rf_test::reset();
    return send_snapshot(req);
}

esp_err_t HttpApi::rf_stream_handler(httpd_req_t* req) {
    const auto raw = read_body(req, 64);
    if (raw.empty()) return send_json_error(req, "400 Bad Request", "empty or oversized body");
    cJSON* root = cJSON_ParseWithLength(raw.data(), raw.size());
    const cJSON* enabled = root ? cJSON_GetObjectItemCaseSensitive(root, "enabled") : nullptr;
    if (!cJSON_IsBool(enabled)) {
        cJSON_Delete(root);
        return send_json_error(req, "400 Bad Request", "missing bool 'enabled'");
    }
    const bool on = cJSON_IsTrue(enabled);
    cJSON_Delete(root);

    if (!rf_test::set_stream(on)) {
        return send_json_error(req, "409 Conflict", "real NMEA is flowing, dummy stream refused");
    }
    return send_snapshot(req);
}

}  // namespace http_api
