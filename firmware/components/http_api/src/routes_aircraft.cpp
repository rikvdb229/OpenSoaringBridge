#include "http_api/server.hpp"

#include "internal.hpp"

#include <esp_log.h>

namespace http_api {

using namespace http_api::detail;

// /api/aircraft — device-level aircraft identity snapshot until Phase 6.
esp_err_t HttpApi::aircraft_handler(httpd_req_t* req) {
    if (req->method == HTTP_GET) {
        httpd_resp_set_type(req, CT_JSON);
        return httpd_resp_sendstr(req, R"({"reg":"","type":"","compid":"","cls":""})");
    }
    if (req->method == HTTP_PUT) {
        (void)read_body(req);
        ESP_LOGI(TAG, "PUT /api/aircraft — stub (Phase 6)");
        return send_json_ok(req);
    }
    return send_json_error(req, "405 Method Not Allowed", "GET or PUT");
}

}  // namespace http_api
