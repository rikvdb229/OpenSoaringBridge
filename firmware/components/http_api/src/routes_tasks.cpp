#include "http_api/server.hpp"

#include "internal.hpp"

#include <cstddef>
#include <span>
#include <string>

#include <cJSON.h>

#include "config_store/config_store.hpp"
#include "sd_store/sd_store.hpp"
#include "task_store/task_store.hpp"
#include "telemetry/task.hpp"

namespace http_api {

using namespace http_api::detail;

// ─── Task library (Phase 6d) ──────────────────────────────────────────────
// Storage: /userdata/tasks.json on the shared LittleFS partition (task_store).
// Tasks reference waypoints by NAME (resolved against wp_store at use time);
// renames in the waypoint library propagate, deletions surface as missing
// slots in the portal task picker.

namespace {

constexpr std::size_t kTaskUploadMaxBytes = 32 * 1024;  // 100 tasks × 32 wps × ~32 B + headroom

bool load_tasks_body(httpd_req_t* req, std::string& body_out) {
    char query[128] = {};
    char file[64]   = {};
    if (httpd_req_get_url_query_str(req, query, sizeof query) == ESP_OK &&
        httpd_query_key_value(query, "sd", file, sizeof file) == ESP_OK) {
        if (!sd_store::status().mounted) {
            send_json_error(req, "503 Service Unavailable", "sd_not_present");
            return false;
        }
        if (!sd_store::read_tasks_file(file, body_out)) {
            send_json_error(req, "404 Not Found", "sd_file_not_found");
            return false;
        }
        return true;
    }
    body_out = read_body(req, kTaskUploadMaxBytes);
    if (body_out.empty() && req->content_len > 0) {
        send_json_error(req, "413 Payload Too Large", "upload too big");
        return false;
    }
    return true;
}

bool is_task_schema_reason(const std::string& r) {
    // Anything we generate from telemetry::parse_tasks_json that's a
    // "structure/contract" failure rather than a JSON-syntax failure.
    return r == "missing_name" || r == "empty_name" || r == "duplicate_name" ||
           r == "expected_array" || r == "expected_object" ||
           r == "missing_waypoints" || r == "empty_waypoints" ||
           r == "too_many_waypoints" || r == "empty_waypoint" ||
           r == "expected_waypoints_array";
}

esp_err_t send_tasks_parse_error(httpd_req_t* req, const telemetry::ParseError& e) {
    cJSON* err = cJSON_CreateObject();
    if (e.reason == "too_many") {
        cJSON_AddStringToObject(err, "error", "too_many");
        cJSON_AddNumberToObject(err, "limit", static_cast<double>(telemetry::kMaxTasks));
        httpd_resp_set_status(req, "413 Payload Too Large");
        return send_cjson(req, err, R"({"error":"too_many"})");
    }
    cJSON_AddStringToObject(err, "error", is_task_schema_reason(e.reason) ? "schema" : "parse_failed");
    cJSON_AddNumberToObject(err, "line",   static_cast<double>(e.line));
    cJSON_AddStringToObject(err, "reason", e.reason.c_str());
    httpd_resp_set_status(req, "400 Bad Request");
    return send_cjson(req, err, R"({"error":"parse_failed"})");
}

}  // namespace

esp_err_t HttpApi::tasks_handler(httpd_req_t* req) {
    if (req->method == HTTP_GET) {
        const auto tasks = task_store::list();
        const std::string text = telemetry::serialize_tasks_json(tasks);
        httpd_resp_set_type(req, CT_JSON);
        return httpd_resp_send(req, text.data(), static_cast<ssize_t>(text.size()));
    }
    if (req->method == HTTP_PUT) {
        std::string body;
        if (!load_tasks_body(req, body)) return ESP_OK;

        auto r = telemetry::parse_tasks_json(body);
        if (!r.has_value()) return send_tasks_parse_error(req, r.error());

        const std::size_t replaced = task_store::list().size();
        if (!task_store::replace_all(*r)) {
            return send_json_error(req, "507 Insufficient Storage", "replace_all failed");
        }
        // Auto-mirror to SD as a known-valid backup. See routes_pilots
        // for rationale — never fails the request when the card is absent.
        const bool sd_ok = sd_store::status().mounted
                          ? task_store::export_to_sd({})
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

// GET /api/tasks/export — see routes_pilots.cpp's pilots_export_handler for
// the ?sd=1 / ?name=<basename> contract. Same shape: download by default,
// SD-write when ?sd=1, optional sanitized basename via ?name.
esp_err_t HttpApi::tasks_export_handler(httpd_req_t* req) {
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
        if (!task_store::export_to_sd(basename)) {
            return send_json_error(req, "507 Insufficient Storage", "export_to_sd failed");
        }
        std::string path = "/sdcard/tasks/";
        path.append(basename.empty() ? "tasks.json" : basename);
        cJSON* root = cJSON_CreateObject();
        cJSON_AddBoolToObject(root, "ok", true);
        cJSON_AddStringToObject(root, "path", path.c_str());
        return send_cjson(req, root);
    }

    const auto tasks = task_store::list();
    const auto text  = telemetry::serialize_tasks_json(tasks);
    httpd_resp_set_type(req, CT_JSON);
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"tasks.json\"");
    return httpd_resp_send(req, text.data(), static_cast<ssize_t>(text.size()));
}

esp_err_t HttpApi::sd_tasks_handler(httpd_req_t* req) {
    if (!sd_store::status().mounted) {
        return send_json_error(req, "503 Service Unavailable", "sd_not_present");
    }
    const std::string exts[] = {".json"};
    auto files = sd_store::list_dir("tasks", std::span<const std::string>(exts));
    cJSON* root = cJSON_CreateArray();
    for (const auto& f : files) cJSON_AddItemToArray(root, cJSON_CreateString(f.c_str()));
    return send_cjson(req, root, "[]");
}

// GET    /api/recent-task — single-task object or 204 No Content.
// DELETE /api/recent-task — clears the slot.
esp_err_t HttpApi::recent_task_handler(httpd_req_t* req) {
    if (req->method == HTTP_GET) {
        telemetry::Task t;
        if (!config_store::load_recent_task(t)) {
            httpd_resp_set_status(req, "204 No Content");
            return httpd_resp_send(req, nullptr, 0);
        }
        const std::string text = telemetry::serialize_task_object(t);
        httpd_resp_set_type(req, CT_JSON);
        return httpd_resp_send(req, text.data(), static_cast<ssize_t>(text.size()));
    }
    if (req->method == HTTP_DELETE) {
        config_store::clear_recent_task();
        return send_json_ok(req);
    }
    return send_json_error(req, "405 Method Not Allowed", "GET or DELETE");
}

}  // namespace http_api
