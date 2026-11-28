#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

#include <esp_err.h>
#include <esp_http_server.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include <cJSON.h>

#include "telemetry/live_state.hpp"

// Embedded static asset — see EMBED_FILES in CMakeLists.txt. Built by
// tools/bundle_portal.py: portal.{html,css,js} are concatenated and
// gzipped at build time. Served verbatim with Content-Encoding: gzip
// from routes_status.cpp::root_handler.
extern const char index_html_gz_start[] asm("_binary_index_html_gz_start");
extern const char index_html_gz_end[]   asm("_binary_index_html_gz_end");

namespace http_api {

class HttpApi;

namespace detail {

extern const char TAG[];

extern const char CT_HTML[];
extern const char CT_JSON[];
extern const char CT_BINARY[];
extern const char ARCHIVE_BOUNDARY[];

// Capability-cache persistence: caps_json + a SER+SWVER discriminator. SER is
// the FLARM's globally-unique serial; SWVER catches firmware updates on the
// same device. A mismatch on either forces a full re-probe on next boot.
extern const char CAPS_NVS_NS[];
extern const char CAPS_NVS_JSON[];
extern const char CAPS_NVS_DISC[];

void save_caps_to_nvs(const std::string& json, const std::string& disc);
bool load_caps_from_nvs(std::string& json_out, std::string& disc_out);

HttpApi* api_from(httpd_req_t* req);

// Append a JSON-escaped string to `out` (including surrounding quotes).
// Handles the subset of FLARM-typed fields we deal with; not a general encoder.
void append_json_string(std::string& out, std::string_view s);

esp_err_t send_json_error(httpd_req_t* req, const char* status, const char* msg);

esp_err_t send_json_ok(httpd_req_t* req, std::string_view literal = R"({"ok":true})");

// Scan /sdcard/igc/ for files starting with `prefix` and decode the
// trailing two-digit FF (flight-of-day) field per the FAI long-form
// IGC filename spec. Returns the highest FF seen + 1 (so the new file
// gets the next slot). Capped at 99; the rare overflow case falls back
// on uniquify_igc_filename's "(1)/(2)/…" suffix.
int next_flight_of_day(const char* prefix);

// Build the SD-side IGC filename for one downloaded flight, using the
// manufacturer + unit-id from the IGC A-record (first 7 bytes of the file:
// `A` + 3-char manuf + 3-char unit-id). The A-record is read off the
// download stream by the caller and passed in here; it's the only
// authoritative source for the manuf code (FLA = GFAC-approved FLARM,
// XFL = non-cert Classic with SD logger, etc. — the device tells us which).
//
// Three filename forms:
//   YYYY-MM-DD-{MMM}-{NNN}-FF.igc   when both `igc_a_manuf` and
//                                   `igc_a_unit` are 3 alphanumeric chars
//                                   (FAI long-form, mirrors A-record)
//   YYYY-MM-DD-flarm-FULLSER-FF.igc when A-record is missing/corrupt
//                                   (lowercase signals "not an IGC A-record")
//   flight_NNN_uptime_<s>.igc       when `override_date_iso` is invalid
//                                   (pre-first-fix; rather not fabricate)
//
// `override_date_iso` (YYYY-MM-DD) is the FLIGHT's own date from
// FlightInfo.date — the only valid source. live.utc_date is "now" and
// using it mis-tags any flight downloaded later than its own day.
//
// FF = flight-of-day count, computed from existing same-day files on the SD.
void build_igc_filename(char* out, std::size_t out_sz,
                        int flight_idx,
                        const telemetry::LiveState& live,
                        std::string_view override_date_iso = {},
                        std::string_view igc_a_manuf = {},
                        std::string_view igc_a_unit  = {},
                        int flight_of_day = 0);

// Streaming temp name for the SD mirror, used while a download is still
// in-flight and the A-record hasn't been observed yet. Format:
// `.dl_<idx>_<uptime_ms>.tmp` — leading dot keeps it out of the user-visible
// listing on most file managers; ".tmp" suffix flags it for the caller's
// sweep on next mount if a crash leaves it behind.
void build_temp_igc_filename(char* out, std::size_t out_sz, int flight_idx);

// Capture up to the first 7 bytes of an IGC stream into `buf`. Idempotent
// per-chunk; once `filled == 7` it no-ops. Designed to be called from the
// chunked-download callback before any other processing.
void capture_a_record(std::array<char, 7>& buf,
                      std::size_t& filled,
                      const std::uint8_t* data,
                      std::size_t len);

// Parse the captured A-record buffer. Returns true and fills `manuf_out` /
// `unit_out` with 3-char string_views into `buf` when the bytes form a
// valid IGC A-record (`'A'` + 6 alphanumeric). Otherwise returns false and
// the views are unchanged — the caller falls back to lowercase-flarm form.
bool extract_a_record_fields(const std::array<char, 7>& buf,
                             std::size_t filled,
                             std::string_view& manuf_out,
                             std::string_view& unit_out);

// Windows-style "name (1).igc", "name (2).igc", … suffix when the chosen
// name already exists on the SD.
void uniquify_igc_filename(char* name, std::size_t name_sz);

// Finish an SD download: move /sdcard/igc/<temp> to <final_name>. When a
// byte-identical file already has that name (the flight was saved to SD
// before and is now downloaded again), the temp file is dropped and the
// existing copy kept. A different file under that name gets a " (n)" suffix
// via uniquify_igc_filename, so nothing is overwritten. `final_name` holds
// the name actually used; false means the rename failed and temp was kept.
bool finalize_sd_igc(const char* temp, char* final_name, std::size_t final_sz);

// Read the request body up to max_bytes; returns empty string if body is
// larger (caller should error out).
std::string read_body(httpd_req_t* req, std::size_t max_bytes = 16 * 1024);

// Value of `key` in the request's query string, or "" when absent or longer
// than `max_len`.
std::string query_value(httpd_req_t* req, const char* key, std::size_t max_len = 32);

// Async dispatch helper.
esp_err_t dispatch_async(httpd_req_t* req,
                         const char* task_name,
                         std::size_t stack_bytes,
                         UBaseType_t prio,
                         std::function<void(httpd_req_t*)> fn);

// Schedule esp_restart() in `delay_ms` milliseconds.
void schedule_reboot(int delay_ms, const char* task_name);

// Percent-decode a URI path segment. Used by the SD-file handlers
// (igc/ddb leaf-name extraction) so a filename containing space or
// parens — e.g. `2026-04-02-FLA-8W5-01 (1).igc` produced by
// uniquify_igc_filename — round-trips correctly through DELETE/GET.
// Lenient on malformed `%xy` sequences (passes them through unchanged
// rather than failing the whole request); the downstream
// path-traversal guard rejects anything with `/` `\\` or leading `.`.
std::string url_decode(std::string_view s);

// Sanitize a user-supplied SD-export basename. `input` is the raw query
// parameter; `expected_ext` is the canonical extension for this object
// type ("cup", "json", …) — supplied without leading dot. Returns a
// path-traversal-safe leaf filename, or empty on rejection.
//
// Rules:
//  - Whitelist `[A-Za-z0-9._\- ]`; anything else collapses to '_'.
//  - Reject empty, "." or ".." after sanitization.
//  - Reject any '/', '\\', or NUL in the input outright (rather than
//    silently rewriting them — a path-traversal attempt deserves a 400).
//  - Cap basename length at 64 chars before adding the extension.
//  - If the sanitized name doesn't already end in `.expected_ext`
//    (case-insensitive), append it.
//
// The result is suitable to concatenate to a fixed parent directory. The
// caller is still responsible for confining writes to that directory
// (sd_store does this by treating the value as a leaf).
std::string sanitize_sd_basename(std::string_view input, std::string_view expected_ext);

// RAII scope guard for FreeRTOS semaphores. Takes the semaphore on
// construction (portMAX_DELAY) and gives it back on destruction. Eliminates
// the take/.../give boilerplate that's easy to skip on an error path —
// any early `return` inside the scope still releases the lock cleanly.
//
// Usage:
//     {
//         SemaphoreGuard g(self->flarm_write_mutex_);
//         // ... critical section ...
//     }  // released here
class SemaphoreGuard {
 public:
    explicit SemaphoreGuard(SemaphoreHandle_t sem) : sem_(sem) {
        xSemaphoreTake(sem_, portMAX_DELAY);
    }
    ~SemaphoreGuard() { xSemaphoreGive(sem_); }
    SemaphoreGuard(const SemaphoreGuard&)            = delete;
    SemaphoreGuard& operator=(const SemaphoreGuard&) = delete;
 private:
    SemaphoreHandle_t sem_;
};

// Send a JSON response built from a cJSON tree. Sets Content-Type, prints
// the tree, sends it, then frees both the print buffer AND the tree. On a
// null root or print failure, falls back to `fallback` so the client always
// gets *something* JSON-shaped. Caller is responsible for setting any
// non-200 status (httpd_resp_set_status) or extra headers BEFORE calling.
esp_err_t send_cjson(httpd_req_t* req, cJSON* root,
                     const char* fallback = R"({"ok":true})");

}  // namespace detail
}  // namespace http_api
