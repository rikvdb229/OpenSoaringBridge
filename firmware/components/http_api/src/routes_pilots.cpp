#include "http_api/server.hpp"

#include "internal.hpp"

#include <cstddef>
#include <span>
#include <string>

#include <cJSON.h>
#include <esp_log.h>

#include "pilot_store/pilot_store.hpp"
#include "sd_store/sd_store.hpp"
#include "telemetry/pilot.hpp"

namespace http_api {

using namespace http_api::detail;

namespace {

constexpr std::size_t kPilotUploadMaxBytes = 64 * 1024;  // 500 names @ 40 B = ~20 KB; 3x headroom

// Resolve PUT /api/pilots body source: ?sd=<file> reads from SD, otherwise
// reads request body. Returns false when SD requested but unavailable / file
// missing (response already written).
bool load_pilots_body(httpd_req_t* req, std::string& body_out) {
    char query[128] = {};
    char file[64]   = {};
    if (httpd_req_get_url_query_str(req, query, sizeof query) == ESP_OK &&
        httpd_query_key_value(query, "sd", file, sizeof file) == ESP_OK) {
        if (!sd_store::status().mounted) {
            send_json_error(req, "503 Service Unavailable", "sd_not_present");
            return false;
        }
        if (!sd_store::read_pilots_file(file, body_out)) {
            send_json_error(req, "404 Not Found", "sd_file_not_found");
            return false;
        }
        return true;
    }
    body_out = read_body(req, kPilotUploadMaxBytes);
    if (body_out.empty() && req->content_len > 0) {
        send_json_error(req, "413 Payload Too Large", "upload too big");
        return false;
    }
    return true;
}

// Schema-level reasons surface as 400 {error:"schema",...}; everything else is
// a parse-syntax error → 400 {error:"parse_failed",...}.
bool is_schema_reason(const std::string& r) {
    return r == "missing_name" || r == "empty_name" || r == "duplicate_name" ||
           r == "expected_array" || r == "expected_object";
}

esp_err_t send_pilots_parse_error(httpd_req_t* req, const telemetry::ParseError& e) {
    cJSON* err = cJSON_CreateObject();
    if (e.reason == "too_many") {
        cJSON_AddStringToObject(err, "error", "too_many");
        cJSON_AddNumberToObject(err, "limit", static_cast<double>(telemetry::kMaxPilots));
        httpd_resp_set_status(req, "413 Payload Too Large");
        return send_cjson(req, err, R"({"error":"too_many"})");
    }
    cJSON_AddStringToObject(err, "error", is_schema_reason(e.reason) ? "schema" : "parse_failed");
    cJSON_AddNumberToObject(err, "line",   static_cast<double>(e.line));
    cJSON_AddStringToObject(err, "reason", e.reason.c_str());
    httpd_resp_set_status(req, "400 Bad Request");
    return send_cjson(req, err, R"({"error":"parse_failed"})");
}

}  // namespace

esp_err_t HttpApi::pilots_handler(httpd_req_t* req) {
    if (req->method == HTTP_GET) {
        const auto pilots = pilot_store::list();
        const std::string text = telemetry::serialize_pilots_json(pilots);
        httpd_resp_set_type(req, CT_JSON);
        return httpd_resp_send(req, text.data(), static_cast<ssize_t>(text.size()));
    }
    if (req->method == HTTP_PUT) {
        std::string body;
        if (!load_pilots_body(req, body)) return ESP_OK;

        auto r = telemetry::parse_pilots_json(body);
        if (!r.has_value()) return send_pilots_parse_error(req, r.error());

        const std::size_t replaced = pilot_store::list().size();
        if (!pilot_store::replace_all(*r)) {
            return send_json_error(req, "507 Insufficient Storage", "replace_all failed");
        }
        // Auto-mirror to SD on every successful upload so the SD card always
        // holds a known-valid backup. Failure (no card / mount fault) is
        // logged but never fails the request — LittleFS is the source of
        // truth at runtime; SD is the disaster-recovery copy.
        const bool sd_ok = sd_store::status().mounted
                          ? pilot_store::export_to_sd({})
                          : false;
        cJSON* root = cJSON_CreateObject();
        cJSON_AddBoolToObject(root, "ok", true);
        cJSON_AddNumberToObject(root, "count",    static_cast<double>(r->size()));
        cJSON_AddNumberToObject(root, "replaced", static_cast<double>(replaced));
        cJSON_AddBoolToObject(root, "sd_mirrored", sd_ok);
        return send_cjson(req, root);
    }
    return send_json_error(req, "405 Method Not Allowed", "GET or PUT");
}

// GET /api/pilots/export — download as pilots.json, OR write to SD when ?sd=1.
// Optional `?name=<basename>` overrides the SD filename so pilots can park
// region-specific copies (e.g. `2026-04-27-italy.json`) without overwriting
// the canonical `pilots.json`. The basename is sanitized server-side.
esp_err_t HttpApi::pilots_export_handler(httpd_req_t* req) {
    char query[192] = {};
    char sd_flag[8] = {};
    char name_raw[96] = {};
    const bool has_query =
        httpd_req_get_url_query_str(req, query, sizeof query) == ESP_OK;
    const bool to_sd = has_query &&
        httpd_query_key_value(query, "sd", sd_flag, sizeof sd_flag) == ESP_OK &&
        sd_flag[0] == '1';
    const bool has_name = has_query &&
        httpd_query_key_value(query, "name", name_raw, sizeof name_raw) == ESP_OK &&
        name_raw[0] != '\0';

    if (to_sd) {
        if (!sd_store::status().mounted) {
            return send_json_error(req, "503 Service Unavailable", "sd_not_present");
        }
        std::string basename;
        if (has_name) {
            basename = sanitize_sd_basename(name_raw, "json");
            if (basename.empty()) {
                return send_json_error(req, "400 Bad Request", "invalid name");
            }
        }
        if (!pilot_store::export_to_sd(basename)) {
            return send_json_error(req, "507 Insufficient Storage", "export_to_sd failed");
        }
        std::string path = "/sdcard/pilots/";
        path.append(basename.empty() ? "pilots.json" : basename);
        cJSON* root = cJSON_CreateObject();
        cJSON_AddBoolToObject(root, "ok", true);
        cJSON_AddStringToObject(root, "path", path.c_str());
        return send_cjson(req, root);
    }

    const auto pilots = pilot_store::list();
    const auto text   = telemetry::serialize_pilots_json(pilots);
    httpd_resp_set_type(req, CT_JSON);
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"pilots.json\"");
    return httpd_resp_send(req, text.data(), static_cast<ssize_t>(text.size()));
}

// GET /api/sd/pilots — list /sdcard/pilots/*.json.
esp_err_t HttpApi::sd_pilots_handler(httpd_req_t* req) {
    if (!sd_store::status().mounted) {
        return send_json_error(req, "503 Service Unavailable", "sd_not_present");
    }
    const std::string exts[] = {".json"};
    auto files = sd_store::list_dir("pilots", std::span<const std::string>(exts));
    cJSON* root = cJSON_CreateArray();
    for (const auto& f : files) cJSON_AddItemToArray(root, cJSON_CreateString(f.c_str()));
    return send_cjson(req, root, "[]");
}

}  // namespace http_api
