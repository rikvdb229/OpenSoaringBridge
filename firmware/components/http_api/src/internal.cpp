#include "internal.hpp"

#include "http_api/server.hpp"

#include <cctype>
#include <cstdio>
#include <cstring>
#include <memory>
#include <span>

#include <esp_log.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <nvs.h>

#include "sd_store/sd_store.hpp"

namespace http_api {
namespace detail {

const char TAG[] = "http_api";

const char CT_HTML[]   = "text/html; charset=utf-8";
const char CT_JSON[]   = "application/json";
const char CT_BINARY[] = "application/octet-stream";
const char ARCHIVE_BOUNDARY[] = "cfb-archive-boundary-4c9e7a";

const char CAPS_NVS_NS[]   = "http_api";
const char CAPS_NVS_JSON[] = "caps_json";
const char CAPS_NVS_DISC[] = "caps_disc";

namespace {
bool nvs_read_str(nvs_handle_t h, const char* key, std::string& out) {
    size_t sz = 0;
    if (nvs_get_str(h, key, nullptr, &sz) != ESP_OK || sz == 0) return false;
    std::string s(sz, '\0');
    if (nvs_get_str(h, key, s.data(), &sz) != ESP_OK) return false;
    if (!s.empty() && s.back() == '\0') s.pop_back();
    out = std::move(s);
    return true;
}
}  // namespace

void save_caps_to_nvs(const std::string& json, const std::string& disc) {
    nvs_handle_t h = 0;
    if (nvs_open(CAPS_NVS_NS, NVS_READWRITE, &h) != ESP_OK) {
        ESP_LOGW(TAG, "caps NVS open failed — persistence skipped");
        return;
    }
    esp_err_t err = nvs_set_str(h, CAPS_NVS_JSON, json.c_str());
    if (err == ESP_OK) err = nvs_set_str(h, CAPS_NVS_DISC, disc.c_str());
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err != ESP_OK) ESP_LOGW(TAG, "caps NVS save failed: %d", err);
}

bool load_caps_from_nvs(std::string& json_out, std::string& disc_out) {
    nvs_handle_t h = 0;
    if (nvs_open(CAPS_NVS_NS, NVS_READONLY, &h) != ESP_OK) return false;
    const bool ok = nvs_read_str(h, CAPS_NVS_JSON, json_out) &&
                    nvs_read_str(h, CAPS_NVS_DISC, disc_out);
    nvs_close(h);
    return ok && !json_out.empty() && !disc_out.empty();
}

HttpApi* api_from(httpd_req_t* req) { return static_cast<HttpApi*>(req->user_ctx); }

// Append a JSON-escaped string to `out` (including surrounding quotes).
// Handles the subset of FLARM-typed fields we deal with; not a general encoder.
void append_json_string(std::string& out, std::string_view s) {
    out.push_back('"');
    for (char c : s) {
        switch (c) {
            case '"':  out.append("\\\""); break;
            case '\\': out.append("\\\\"); break;
            case '\b': out.append("\\b");  break;
            case '\f': out.append("\\f");  break;
            case '\n': out.append("\\n");  break;
            case '\r': out.append("\\r");  break;
            case '\t': out.append("\\t");  break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char esc[8];
                    std::snprintf(esc, sizeof(esc), "\\u%04x", c);
                    out.append(esc);
                } else {
                    out.push_back(c);
                }
        }
    }
    out.push_back('"');
}

esp_err_t send_json_error(httpd_req_t* req, const char* status, const char* msg) {
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, CT_JSON);
    std::string body = R"({"error":)";
    append_json_string(body, msg);
    body.push_back('}');
    return httpd_resp_sendstr(req, body.c_str());
}

esp_err_t send_json_ok(httpd_req_t* req, std::string_view literal) {
    httpd_resp_set_type(req, CT_JSON);
    return httpd_resp_send(req, literal.data(), static_cast<ssize_t>(literal.size()));
}

esp_err_t send_cjson(httpd_req_t* req, cJSON* root, const char* fallback) {
    httpd_resp_set_type(req, CT_JSON);
    char* j = root ? cJSON_PrintUnformatted(root) : nullptr;
    const esp_err_t e = httpd_resp_sendstr(req, j ? j : fallback);
    if (j) cJSON_free(j);
    if (root) cJSON_Delete(root);
    return e;
}

// Scan /sdcard/igc/ for files matching the pattern `<prefix>-NN.igc` and
// return the highest NN seen, or 0 if none. Used to compute the next
// "flight-of-the-day" number per the long-form FAI IGC filename
// convention `YYYY-MM-DD-mmm-XXX-NN.igc`. We always use the -NN suffix
// (starting at -01); the next save picks max_seen + 1.
int max_flight_of_day_suffix(const char* prefix) {
    int max_seen = 0;
    const std::size_t plen = std::strlen(prefix);
    constexpr std::size_t kSuffixLen = 6;  // "-NN.igc"
    for (const auto& name : sd_store::list_igc()) {
        if (name.size() != plen + kSuffixLen) continue;
        if (std::memcmp(name.data(), prefix, plen) != 0) continue;
        if (name[plen] != '-')                continue;
        if (std::memcmp(name.data() + plen + 3, ".igc", 4) != 0) continue;
        const char a = name[plen + 1];
        const char b = name[plen + 2];
        if (a < '0' || a > '9' || b < '0' || b > '9') continue;
        const int nn = (a - '0') * 10 + (b - '0');
        if (nn > max_seen) max_seen = nn;
    }
    return max_seen;
}

// Build the SD-side IGC filename for one downloaded flight. The
// manufacturer + unit-id come from the IGC A-record (first 7 bytes of the
// downloaded file: `A` + 3-char manuf + 3-char unit-id), captured by the
// caller off the stream and passed in here. The A-record is the only
// authoritative source for the manuf code:
//   FLA = GFAC-approved FLARM (PowerMouse+, PowerFLARM-IGC, …)
//   XFL = non-cert Classic FLARM with SD logger
// — the device itself encodes its certification status, so we mirror it.
//
// Filename forms (in priority order):
//
//   YYYY-MM-DD-{MMM}-{NNN}-FF.igc   when igc_a_manuf and igc_a_unit are
//                                   both 3 alphanumeric chars (FAI long
//                                   form, matches the file's A-record).
//
//   YYYY-MM-DD-flarm-FULLSER-FF.igc when A-record is missing / corrupt.
//                                   Lowercase `flarm` makes it visually
//                                   obvious the file lacks a parseable IGC
//                                   A-record; full Classic serial is
//                                   unique per device.
//
//   flight_NNN_uptime_<s>.igc       when override_date_iso is invalid
//                                   (pre-first-fix). Non-standard but
//                                   better than dropping the file.
//
// FF = flight-of-day: `flight_of_day` when the caller knows it (portal, from
// the FLARM's flight list), else a count of existing same-day files on the
// SD so reboots / re-downloads don't reset numbering. Defensive
// uniquify_igc_filename adds "(1)/(2)/…" if a chosen -NN still collides.
//
// Output buffer should be ≥48 bytes.
void build_igc_filename(char* out, std::size_t out_sz,
                        int flight_idx,
                        const telemetry::LiveState& live,
                        std::string_view override_date_iso,
                        std::string_view igc_a_manuf,
                        std::string_view igc_a_unit,
                        int flight_of_day) {
    auto valid_iso = [](std::string_view s) {
        if (s.size() != 10) return false;
        if (s[4] != '-' || s[7] != '-') return false;
        for (std::size_t i = 0; i < 10; ++i) {
            if (i == 4 || i == 7) continue;
            if (s[i] < '0' || s[i] > '9') return false;
        }
        return true;
    };
    auto valid_a_field = [](std::string_view s) {
        if (s.size() != 3) return false;
        for (char c : s) {
            if (!std::isalnum(static_cast<unsigned char>(c))) return false;
        }
        return true;
    };

    if (!valid_iso(override_date_iso)) {
        std::snprintf(out, out_sz, "flight_%03d_uptime_%08lld.igc",
                      flight_idx,
                      static_cast<long long>(esp_timer_get_time() / 1000000LL));
        return;
    }

    char base[64];
    if (valid_a_field(igc_a_manuf) && valid_a_field(igc_a_unit)) {
        std::snprintf(base, sizeof(base), "%.*s-%.3s-%.3s",
                      static_cast<int>(override_date_iso.size()),
                      override_date_iso.data(),
                      igc_a_manuf.data(),
                      igc_a_unit.data());
    } else {
        const std::string& ser = live.serial_full.empty()
            ? (live.serial_3.empty() ? std::string("000") : live.serial_3)
            : live.serial_full;
        std::snprintf(base, sizeof(base), "%.*s-flarm-%s",
                      static_cast<int>(override_date_iso.size()),
                      override_date_iso.data(),
                      ser.c_str());
    }
    // FF = flight of the day. The portal sends it from the FLARM's own flight
    // list (same date, by start time), which is right with or without an SD
    // card. Without it, count the same-day files already on the SD; with no
    // card every flight was "01" and same-day downloads overwrote each other
    // in the browser (bench 2026-11-11).
    int nn = (flight_of_day >= 1 && flight_of_day <= 99)
                 ? flight_of_day
                 : max_flight_of_day_suffix(base) + 1;
    if (nn > 99) nn = 99;
    std::snprintf(out, out_sz, "%s-%02d.igc", base, nn);
}

// Streaming temp name for the SD mirror — used while a download is in
// flight and the A-record hasn't been observed yet. The leading dot keeps
// it out of typical "show files" UIs; the .tmp suffix lets a future sweep
// recognise crash-leftovers from a previous boot. flight_idx + uptime_ms
// is collision-free within a single boot and probabilistically unique
// across reboots (enough for an SD sidecar that gets renamed seconds later).
void build_temp_igc_filename(char* out, std::size_t out_sz, int flight_idx) {
    const long long up_ms = esp_timer_get_time() / 1000LL;
    std::snprintf(out, out_sz, ".dl_%03d_%010lld.tmp", flight_idx, up_ms);
}

// Tap the first 7 bytes of an IGC stream into `buf`. Called from each
// chunk callback before any other processing — once the buffer is full
// (filled == 7) further calls no-op. Cheap enough to invoke unconditionally.
void capture_a_record(std::array<char, 7>& buf,
                      std::size_t& filled,
                      const std::uint8_t* data,
                      std::size_t len) {
    while (filled < buf.size() && len > 0) {
        buf[filled++] = static_cast<char>(*data++);
        --len;
    }
}

// Parse the captured A-record. Format (FAI Annex A): `A` + 3-char IGC
// manufacturer code + 3-char unit-id. Both fields must be alphanumeric.
// On success, returns string_views into `buf` — caller must keep `buf`
// alive while using them.
bool extract_a_record_fields(const std::array<char, 7>& buf,
                             std::size_t filled,
                             std::string_view& manuf_out,
                             std::string_view& unit_out) {
    if (filled < 7) return false;
    if (buf[0] != 'A') return false;
    for (std::size_t i = 1; i < 7; ++i) {
        if (!std::isalnum(static_cast<unsigned char>(buf[i]))) return false;
    }
    manuf_out = std::string_view(&buf[1], 3);
    unit_out  = std::string_view(&buf[4], 3);
    return true;
}

// Windows-style "name (1).igc", "name (2).igc", … suffix when the chosen
// name already exists on the SD. Caps at 99 to bound runtime — beyond that
// the pilot has bigger problems than naming. No-op when the file doesn't
// exist yet (the common case for GPS-time-derived names that include
// seconds).
void uniquify_igc_filename(char* name, std::size_t name_sz) {
    if (sd_store::igc_size(name) == 0) return;
    char* dot = std::strrchr(name, '.');
    if (!dot) return;  // shouldn't happen for our names — bail safely
    const std::string base(name, dot - name);
    const std::string ext(dot);  // includes the leading '.'
    for (int i = 1; i < 100; ++i) {
        char cand[64];
        std::snprintf(cand, sizeof(cand), "%s (%d)%s",
                      base.c_str(), i, ext.c_str());
        if (sd_store::igc_size(cand) == 0) {
            std::snprintf(name, name_sz, "%s", cand);
            return;
        }
    }
}

bool finalize_sd_igc(const char* temp, char* final_name, std::size_t final_sz) {
    if (sd_store::igc_size(final_name) > 0 && sd_store::igc_files_equal(temp, final_name)) {
        sd_store::delete_igc(temp);
        ESP_LOGI(TAG, "SD: %s already on the card, identical; no second copy", final_name);
        return true;
    }
    uniquify_igc_filename(final_name, final_sz);
    if (sd_store::rename_igc(temp, final_name)) return true;
    std::snprintf(final_name, final_sz, "%s", temp);
    return false;
}

// Read the request body up to max_bytes; returns empty string if body is
// larger (caller should error out). Used by stub POST/PUT handlers which
// don't need to parse the body deeply yet.
std::string query_value(httpd_req_t* req, const char* key, std::size_t max_len) {
    const std::size_t qlen = httpd_req_get_url_query_len(req) + 1;
    if (qlen <= 1 || qlen > 256) return {};
    char qbuf[256];
    if (httpd_req_get_url_query_str(req, qbuf, qlen) != ESP_OK) return {};
    char val[64];
    if (max_len >= sizeof(val)) max_len = sizeof(val) - 1;
    if (httpd_query_key_value(qbuf, key, val, max_len + 1) != ESP_OK) return {};
    return val;
}

std::string read_body(httpd_req_t* req, std::size_t max_bytes) {
    std::string out;
    if (req->content_len == 0 || req->content_len > max_bytes) return out;
    out.resize(req->content_len);
    int read_total = 0;
    while (static_cast<std::size_t>(read_total) < req->content_len) {
        const int n = httpd_req_recv(req, out.data() + read_total,
                                     req->content_len - read_total);
        if (n <= 0) { out.clear(); break; }
        read_total += n;
    }
    return out;
}

// Async dispatch helper. Takes ownership of a handler's request via
// httpd_req_async_handler_begin, spawns a FreeRTOS task that calls `fn(req)`,
// then releases the socket with httpd_req_async_handler_complete + self-
// deletes. The httpd worker task is free to service other requests (WS
// upgrades, status polls) the moment `dispatch_async` returns. Essential
// for any handler that spends >100 ms inside the FLARM bincom / PFLAC paths
// — otherwise the WS upgrade queues behind and the progress bar sees no
// client to push to. See project_firmware_phase_state memory for the
// 2026-04-24 evening root-cause investigation.
struct AsyncWork {
    httpd_req_t*                       req;
    std::function<void(httpd_req_t*)>  fn;
};
void async_trampoline(void* arg) {
    std::unique_ptr<AsyncWork> w{static_cast<AsyncWork*>(arg)};
    w->fn(w->req);
    httpd_req_async_handler_complete(w->req);
    vTaskDelete(nullptr);
}
esp_err_t dispatch_async(httpd_req_t* req,
                         const char* task_name,
                         std::size_t stack_bytes,
                         UBaseType_t prio,
                         std::function<void(httpd_req_t*)> fn) {
    httpd_req_t* copy = nullptr;
    if (httpd_req_async_handler_begin(req, &copy) != ESP_OK) {
        return send_json_error(req, "503 Service Unavailable", "no async slots");
    }
    auto* w = new AsyncWork{copy, std::move(fn)};
    if (xTaskCreate(&async_trampoline, task_name, stack_bytes,
                    w, prio, nullptr) != pdPASS) {
        delete w;
        httpd_req_async_handler_complete(copy);
        return send_json_error(req, "503 Service Unavailable", "task creation failed");
    }
    return ESP_OK;
}

// Schedule esp_restart() in `delay_ms` milliseconds. The whole point of
// deferring is so the in-flight HTTP response gets flushed before the SoC
// resets. Falls back to an inline delay+restart on the calling task if
// FreeRTOS can't spawn a worker — the 200 response is already on the wire,
// so the worst case is the httpd worker blocks for `delay_ms` then resets.
void schedule_reboot(int delay_ms, const char* task_name) {
    struct Args { int delay_ms; };
    auto* args = new Args{delay_ms};
    if (xTaskCreate([](void* a){
            std::unique_ptr<Args> u{static_cast<Args*>(a)};
            vTaskDelay(pdMS_TO_TICKS(u->delay_ms));
            esp_restart();
        }, task_name, 2048, args, 1, nullptr) != pdPASS) {
        delete args;
        ESP_LOGW(TAG, "schedule_reboot: xTaskCreate(%s) failed — restarting inline",
                 task_name);
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
        esp_restart();
    }
}

std::string url_decode(std::string_view s) {
    auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '%' && i + 2 < s.size()) {
            const int hi = hex(s[i + 1]);
            const int lo = hex(s[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        // We deliberately do NOT translate '+' to space here — the bug
        // we're fixing is in URI paths where '+' is a literal '+'. The
        // form-encoded variant (`application/x-www-form-urlencoded`)
        // would need the +→space mapping; that lives in query-param
        // helpers, not here.
        out.push_back(c);
    }
    return out;
}

std::string sanitize_sd_basename(std::string_view input, std::string_view expected_ext) {
    // Reject hard path separators outright. Silently rewriting "/foo" to
    // "_foo" would mask an attempted traversal; the client should know
    // their input was bad.
    for (char c : input) {
        if (c == '/' || c == '\\' || c == '\0') return {};
    }

    std::string s;
    s.reserve(input.size());
    for (char c : input) {
        const unsigned char u = static_cast<unsigned char>(c);
        const bool ok =
            (u >= 'A' && u <= 'Z') ||
            (u >= 'a' && u <= 'z') ||
            (u >= '0' && u <= '9') ||
            u == '.' || u == '-' || u == '_' || u == ' ';
        s.push_back(ok ? c : '_');
    }

    // Strip leading/trailing dots and spaces — FAT32 drops trailing dots
    // and a leading dot would create a hidden file.
    while (!s.empty() && (s.front() == '.' || s.front() == ' ')) s.erase(s.begin());
    while (!s.empty() && (s.back()  == '.' || s.back()  == ' ')) s.pop_back();
    if (s.empty() || s == "." || s == "..") return {};

    // Cap length before adding the extension.
    constexpr std::size_t kMaxBasename = 64;
    if (s.size() > kMaxBasename) s.resize(kMaxBasename);

    // Append canonical extension when not already present (case-insensitive).
    if (!expected_ext.empty()) {
        std::string suffix(".");
        suffix.append(expected_ext);
        const bool has_ext = s.size() >= suffix.size() && [&]{
            for (std::size_t i = 0; i < suffix.size(); ++i) {
                const char a = s[s.size() - suffix.size() + i];
                const char b = suffix[i];
                if (std::tolower(static_cast<unsigned char>(a)) !=
                    std::tolower(static_cast<unsigned char>(b))) return false;
            }
            return true;
        }();
        if (!has_ext) s.append(suffix);
    }
    return s;
}

}  // namespace detail

// ---- FLARM-presence fast-fail ----------------------------------------------
// Reuses telemetry::Telemetry::classify_link() so we agree with the
// /api/status response and the portal's status-pill state — single
// source of truth for "is the FLARM there?". 3 s of UART1 silence flips
// to OFFLINE; a fresh NMEA byte clears it within the next status poll.

bool HttpApi::send_503_if_flarm_offline(httpd_req_t* req) {
    auto* self = detail::api_from(req);
    const std::int64_t now_us = esp_timer_get_time();
    const auto link = self->tel_.classify_link(now_us, self->mgr_.download_session_active());
    if (link != telemetry::LinkMode::Offline) return false;
    detail::send_json_error(req, "503 Service Unavailable", "flarm_offline");
    return true;
}

}  // namespace http_api
