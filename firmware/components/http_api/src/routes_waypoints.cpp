#include "http_api/server.hpp"

#include "internal.hpp"

#include <algorithm>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <cJSON.h>

#include "sd_store/sd_store.hpp"
#include "telemetry/waypoint.hpp"
#include "wp_store/wp_store.hpp"

namespace http_api {

using namespace http_api::detail;

// ─── Waypoint library (Phase 6b) ─────────────────────────────────────────
// Storage lives in the shared `userdata` LittleFS partition (wp_store). SD card is a
// transport medium only — endpoints accept ?sd=<file> to source from
// /sdcard/waypoints/<file> instead of the request body.

namespace {

// Upload max — covers a full 1000-waypoint CUP (~120 KB) with headroom.
constexpr std::size_t kWpUploadMaxBytes = 256 * 1024;

// Parse `body` according to `fmt` and either reply with a 400 error response
// (then return false) or fill `out` (and return true).
bool parse_or_400(httpd_req_t* req, std::string_view body,
                  telemetry::WpFormat fmt, telemetry::ParseResult& out) {
    telemetry::ParseOutcome r =
        (fmt == telemetry::WpFormat::cup) ? telemetry::parse_cup(body) :
        (fmt == telemetry::WpFormat::gpx) ? telemetry::parse_gpx(body) :
                                            telemetry::parse_csv(body);
    if (!r.has_value()) {
        cJSON* err = cJSON_CreateObject();
        cJSON_AddStringToObject(err, "error", "parse_failed");
        cJSON_AddNumberToObject(err, "line",  static_cast<double>(r.error().line));
        cJSON_AddStringToObject(err, "reason", r.error().reason.c_str());
        httpd_resp_set_status(req, "400 Bad Request");
        send_cjson(req, err, R"({"error":"parse_failed"})");
        return false;
    }
    out = std::move(*r);
    return true;
}

// Resolve the body source: ?sd=<file> reads from SD, otherwise read_body.
// Returns false when SD requested but unavailable / file missing (response
// already written).
bool load_body(httpd_req_t* req, std::string& body_out) {
    char query[128] = {};
    char file[64]   = {};
    if (httpd_req_get_url_query_str(req, query, sizeof query) == ESP_OK &&
        httpd_query_key_value(query, "sd", file, sizeof file) == ESP_OK) {
        if (!sd_store::status().mounted) {
            httpd_resp_set_status(req, "503 Service Unavailable");
            send_json_error(req, "503 Service Unavailable", "sd_not_present");
            return false;
        }
        if (!sd_store::read_waypoints_file(file, body_out)) {
            send_json_error(req, "404 Not Found", "sd_file_not_found");
            return false;
        }
        return true;
    }
    body_out = read_body(req, kWpUploadMaxBytes);
    if (body_out.empty() && req->content_len > 0) {
        send_json_error(req, "413 Payload Too Large", "upload too big");
        return false;
    }
    return true;
}

const char* fmt_name(telemetry::WpFormat f) {
    switch (f) {
        case telemetry::WpFormat::cup: return "cup";
        case telemetry::WpFormat::gpx: return "gpx";
        case telemetry::WpFormat::csv: return "csv";
        default:                        return "unknown";
    }
}

}  // namespace

esp_err_t HttpApi::waypoints_handler(httpd_req_t* req) {
    if (req->method == HTTP_GET) {
        const auto wps = wp_store::list();
        cJSON* root = cJSON_CreateArray();
        for (const auto& w : wps) {
            cJSON* o = cJSON_CreateObject();
            cJSON_AddStringToObject(o, "name",    w.name.c_str());
            cJSON_AddStringToObject(o, "code",    w.code.c_str());
            cJSON_AddStringToObject(o, "country", w.country.c_str());
            cJSON_AddNumberToObject(o, "lat",     w.lat_deg);
            cJSON_AddNumberToObject(o, "lon",     w.lon_deg);
            cJSON_AddNumberToObject(o, "elev",    w.elev_m);
            cJSON_AddStringToObject(o, "style",   w.style.c_str());
            cJSON_AddStringToObject(o, "desc",    w.desc.c_str());
            cJSON_AddItemToArray(root, o);
        }
        return send_cjson(req, root, "[]");
    }
    if (req->method == HTTP_PUT) {
        const auto body = read_body(req, kWpUploadMaxBytes);
        cJSON* root = cJSON_Parse(body.c_str());
        if (!cJSON_IsArray(root)) {
            cJSON_Delete(root);
            return send_json_error(req, "400 Bad Request", "expected JSON array");
        }
        const int n = cJSON_GetArraySize(root);
        if (static_cast<std::size_t>(n) > wp_store::kMaxWaypoints) {
            cJSON_Delete(root);
            return send_json_error(req, "413 Payload Too Large", "too many waypoints");
        }
        std::vector<telemetry::Waypoint> wps;
        wps.reserve(static_cast<std::size_t>(n));
        cJSON* item;
        cJSON_ArrayForEach(item, root) {
            telemetry::Waypoint w;
            cJSON* j;
            if ((j = cJSON_GetObjectItem(item, "name")) && cJSON_IsString(j))    w.name    = j->valuestring;
            if ((j = cJSON_GetObjectItem(item, "code")) && cJSON_IsString(j))    w.code    = j->valuestring;
            if ((j = cJSON_GetObjectItem(item, "country")) && cJSON_IsString(j)) w.country = j->valuestring;
            if ((j = cJSON_GetObjectItem(item, "lat"))  && cJSON_IsNumber(j))    w.lat_deg = j->valuedouble;
            if ((j = cJSON_GetObjectItem(item, "lon"))  && cJSON_IsNumber(j))    w.lon_deg = j->valuedouble;
            if ((j = cJSON_GetObjectItem(item, "elev")) && cJSON_IsNumber(j))    w.elev_m  = j->valueint;
            if ((j = cJSON_GetObjectItem(item, "style")) && cJSON_IsString(j))   w.style   = j->valuestring;
            if ((j = cJSON_GetObjectItem(item, "desc"))  && cJSON_IsString(j))   w.desc    = j->valuestring;
            if (w.name.empty()) {
                cJSON_Delete(root);
                return send_json_error(req, "400 Bad Request", "waypoint missing name");
            }
            wps.push_back(std::move(w));
        }
        cJSON_Delete(root);
        if (!wp_store::replace_all(wps)) {
            return send_json_error(req, "507 Insufficient Storage", "replace_all failed");
        }
        return send_json_ok(req);
    }
    return send_json_error(req, "405 Method Not Allowed", "GET or PUT");
}

// POST /api/waypoints/preview — parses (from request body OR ?sd=<file>),
// returns format/count/sample/warnings without committing.
esp_err_t HttpApi::waypoints_preview_handler(httpd_req_t* req) {
    std::string body;
    if (!load_body(req, body)) return ESP_OK;

    const auto fmt = telemetry::detect_format(body);
    if (fmt == telemetry::WpFormat::unknown) {
        return send_json_error(req, "400 Bad Request", "unknown format");
    }
    telemetry::ParseResult pr;
    if (!parse_or_400(req, body, fmt, pr)) return ESP_OK;

    if (pr.waypoints.size() > wp_store::kMaxWaypoints) {
        return send_json_error(req, "413 Payload Too Large", "too many waypoints");
    }

    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "format", fmt_name(fmt));
    cJSON_AddNumberToObject(root, "count",  static_cast<double>(pr.waypoints.size()));
    cJSON* sample = cJSON_AddArrayToObject(root, "sample");
    const std::size_t take = std::min<std::size_t>(10, pr.waypoints.size());
    for (std::size_t i = 0; i < take; ++i) {
        cJSON* o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "name", pr.waypoints[i].name.c_str());
        cJSON_AddNumberToObject(o, "lat",  pr.waypoints[i].lat_deg);
        cJSON_AddNumberToObject(o, "lon",  pr.waypoints[i].lon_deg);
        cJSON_AddItemToArray(sample, o);
    }
    cJSON* warns = cJSON_AddArrayToObject(root, "warnings");
    for (const auto& w : pr.warnings) cJSON_AddItemToArray(warns, cJSON_CreateString(w.c_str()));

    return send_cjson(req, root, "{}");
}

// POST /api/waypoints/import — parse + commit (Replace).
esp_err_t HttpApi::waypoints_import_handler(httpd_req_t* req) {
    std::string body;
    if (!load_body(req, body)) return ESP_OK;

    const auto fmt = telemetry::detect_format(body);
    if (fmt == telemetry::WpFormat::unknown) {
        return send_json_error(req, "400 Bad Request", "unknown format");
    }
    telemetry::ParseResult pr;
    if (!parse_or_400(req, body, fmt, pr)) return ESP_OK;

    if (pr.waypoints.size() > wp_store::kMaxWaypoints) {
        return send_json_error(req, "413 Payload Too Large", "too many waypoints");
    }
    if (!wp_store::replace_all(pr.waypoints)) {
        return send_json_error(req, "507 Insufficient Storage", "replace_all failed");
    }
    // Auto-mirror to SD as a known-valid backup. See routes_pilots
    // for rationale — never fails the request when the card is absent.
    const bool sd_ok = sd_store::status().mounted
                      ? wp_store::export_to_sd({})
                      : false;
    cJSON* root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "ok", true);
    cJSON_AddNumberToObject(root, "count", static_cast<double>(pr.waypoints.size()));
    cJSON_AddBoolToObject(root, "sd_mirrored", sd_ok);
    return send_cjson(req, root);
}

// GET /api/waypoints/export — see routes_pilots.cpp's pilots_export_handler
// for the ?sd=1 / ?name=<basename> contract. Same shape: download by default,
// SD-write when ?sd=1, optional sanitized basename via ?name.
esp_err_t HttpApi::waypoints_export_handler(httpd_req_t* req) {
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
            basename = sanitize_sd_basename(name_raw, "cup");
            if (basename.empty()) {
                return send_json_error(req, "400 Bad Request", "invalid name");
            }
        }
        if (!wp_store::export_to_sd(basename)) {
            return send_json_error(req, "507 Insufficient Storage", "export_to_sd failed");
        }
        std::string path = "/sdcard/waypoints/";
        path.append(basename.empty() ? "library.cup" : basename);
        cJSON* root = cJSON_CreateObject();
        cJSON_AddBoolToObject(root, "ok", true);
        cJSON_AddStringToObject(root, "path", path.c_str());
        return send_cjson(req, root);
    }

    const auto wps  = wp_store::list();
    const auto text = telemetry::serialize_cup(wps);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"library.cup\"");
    return httpd_resp_send(req, text.data(), static_cast<ssize_t>(text.size()));
}

// GET /api/sd/waypoints — list /sdcard/waypoints/*.cup,*.gpx,*.csv.
esp_err_t HttpApi::sd_waypoints_handler(httpd_req_t* req) {
    if (!sd_store::status().mounted) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        return send_json_error(req, "503 Service Unavailable", "sd_not_present");
    }
    const std::string exts[] = {".cup", ".gpx", ".csv"};
    auto files = sd_store::list_dir("waypoints", std::span<const std::string>(exts));
    cJSON* root = cJSON_CreateArray();
    for (const auto& f : files) cJSON_AddItemToArray(root, cJSON_CreateString(f.c_str()));
    return send_cjson(req, root, "[]");
}

}  // namespace http_api
