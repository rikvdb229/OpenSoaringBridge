#include "ws_server/ddb_lookup.hpp"

#include <atomic>

#include <algorithm>
#include <cstring>
#include <dirent.h>
#include <memory>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

#include "ddb_scanner/ddb_scanner.hpp"
#include "ws_server/server.hpp"

namespace ws_server {

namespace {

constexpr char TAG[] = "ddb_lookup";

// Tunables. Queue depth is generous: a session typically queues
// 30-50 lookups total, never bursts past that.
constexpr std::size_t kQueueDepth = 64;
constexpr std::size_t kTaskStack  = 8192;
constexpr UBaseType_t kTaskPrio   = 3;   // < broadcaster (4), > idle

struct State {
    std::string                                    base_dir;        // "/sdcard/ddb" — kept for reload()
    // active_path is read on the lookup hot path and rewritten by
    // ddb_lookup_reload(). path_mu serialises read/write so a reload
    // mid-scan can't free the string out from under fopen().
    std::mutex                                     path_mu;
    std::string                                    active_path;
    QueueHandle_t                                  req_queue = nullptr;
    std::mutex                                     seen_mu;
    std::unordered_set<std::string>                seen;            // ids already requested this session
    // Resolved-payload cache. Populated by lookup_task on every
    // successful resolve; read by ws_server when a new client connects
    // so the client gets the full session history of names. Held under
    // its own mutex (not seen_mu) so the cheap hot-path seen-set check
    // doesn't contend with the slower replay snapshot.
    std::mutex                                     resolved_mu;
    std::unordered_map<std::string, std::string>   resolved;
    bool                                           initialised = false;
    std::atomic<bool> worker_started{false};
};
State g;

// --- helpers ----------------------------------------------------------------

// First *.json in the directory, alphabetical. Mirrors the portal's old
// "active = files[0].name" fallback when no NVS preference is recorded.
std::string find_active_ddb_json(const char* dir) {
    DIR* d = ::opendir(dir);
    if (!d) return {};
    std::vector<std::string> names;
    while (auto* ent = ::readdir(d)) {
        if (ent->d_name[0] == '.') continue;
        const std::size_t n = std::strlen(ent->d_name);
        if (n < 6) continue;  // need at least "x.json"
        if (std::strcmp(ent->d_name + n - 5, ".json") != 0) continue;
        names.emplace_back(ent->d_name);
    }
    ::closedir(d);
    if (names.empty()) return {};
    std::sort(names.begin(), names.end());
    return std::string(dir) + "/" + names.front();
}

// (extract_string_field, find_record_bounds, find_record_for_id, and
// append_json_string moved to firmware/components/ddb_scanner/ on
// 2026-05-03 so they are unit-testable on the host without dragging
// FreeRTOS / esp_http_server into the test binary.)

// --- worker -----------------------------------------------------------------

// Heap-allocated lookup item ferried through the FreeRTOS queue. The
// id is owned by the item; the worker frees it after lookup.
struct LookupRequest {
    std::string id;
};

void lookup_task(void* /*arg*/) {
    while (true) {
        LookupRequest* req = nullptr;
        if (xQueueReceive(g.req_queue, &req, portMAX_DELAY) != pdPASS) continue;
        if (!req) continue;
        std::unique_ptr<LookupRequest> own{req};

        std::string path_snapshot;
        {
            std::lock_guard<std::mutex> lk(g.path_mu);
            path_snapshot = g.active_path;
        }
        const std::int64_t t0 = esp_timer_get_time();
        const std::string rec = ddb_scanner::scan_file_for_id(path_snapshot, own->id);
        const std::int64_t dt = esp_timer_get_time() - t0;
        if (rec.empty()) {
            ESP_LOGD(TAG, "lookup id=%s miss in %lld us",
                     own->id.c_str(), static_cast<long long>(dt));
            continue;
        }
        // Pull the four fields the portal cares about. Field-name
        // fallbacks mirror the old client parser: `registration`/`reg`,
        // `cn`/`competition_id`, `aircraft_model`/`model`, `device_type`.
        std::string reg   = ddb_scanner::extract_string_field(rec, "registration");
        if (reg.empty())   reg   = ddb_scanner::extract_string_field(rec, "reg");
        std::string cn    = ddb_scanner::extract_string_field(rec, "cn");
        if (cn.empty())    cn    = ddb_scanner::extract_string_field(rec, "competition_id");
        std::string model = ddb_scanner::extract_string_field(rec, "aircraft_model");
        if (model.empty()) model = ddb_scanner::extract_string_field(rec, "model");
        std::string type  = ddb_scanner::extract_string_field(rec, "device_type");
        ESP_LOGI(TAG, "resolved id=%s cn=%s reg=%s model=%s in %lld us",
                 own->id.c_str(), cn.c_str(), reg.c_str(), model.c_str(),
                 static_cast<long long>(dt));

        // Build the WS topic frame and hand it to ws_server's broadcaster.
        // We bypass the ring/buffered nmea path because this is a one-
        // shot resolution event, not a periodic stream.
        std::string payload;
        payload.reserve(160 + reg.size() + cn.size() + model.size() + type.size()
                        + own->id.size());
        payload.append(R"({"topic":"ddb","data":{"id":)");
        ddb_scanner::append_json_string(payload, own->id);
        payload.append(R"(,"cn":)");
        ddb_scanner::append_json_string(payload, cn);
        payload.append(R"(,"reg":)");
        ddb_scanner::append_json_string(payload, reg);
        payload.append(R"(,"model":)");
        ddb_scanner::append_json_string(payload, model);
        payload.append(R"(,"type":)");
        ddb_scanner::append_json_string(payload, type);
        payload.append("}}");
        // Cache the formatted payload BEFORE broadcasting so that any
        // client connecting concurrently with this resolve gets the
        // entry via the new-client replay path. Without this, the
        // resolve-before-client case (bridge boots, sim is already
        // streaming, lookup completes a couple seconds before the
        // first browser arrives) leaves the entry permanently
        // invisible.
        {
            std::lock_guard<std::mutex> lk(g.resolved_mu);
            g.resolved[own->id] = payload;
        }
        broadcast_ddb_payload(payload);
    }
}

}  // namespace

// --- public API -------------------------------------------------------------

void ddb_lookup_init(const char* sd_dir) {
    if (g.initialised) {
        ESP_LOGW(TAG, "init called twice — ignoring");
        return;
    }
    g.base_dir    = sd_dir ? std::string(sd_dir) : std::string{};
    g.active_path = sd_dir ? find_active_ddb_json(sd_dir) : std::string{};
    if (g.active_path.empty()) {
        ESP_LOGI(TAG, "no DDB found in %s — lookups will return miss",
                 sd_dir ? sd_dir : "(null)");
    } else {
        ESP_LOGI(TAG, "active DDB: %s", g.active_path.c_str());
    }
    g.req_queue = xQueueCreate(kQueueDepth, sizeof(LookupRequest*));
    if (!g.req_queue) {
        ESP_LOGE(TAG, "xQueueCreate failed — DDB resolution disabled");
        return;
    }
    g.initialised = true;
}

std::string ddb_lookup_reload() {
    if (!g.initialised) return {};
    std::string new_path = find_active_ddb_json(g.base_dir.c_str());
    {
        std::lock_guard<std::mutex> lk(g.path_mu);
        g.active_path = new_path;
    }
    {
        std::lock_guard<std::mutex> lk(g.seen_mu);
        g.seen.clear();
    }
    {
        std::lock_guard<std::mutex> lk(g.resolved_mu);
        g.resolved.clear();
    }
    if (new_path.empty()) {
        ESP_LOGI(TAG, "reload: no DDB found in %s", g.base_dir.c_str());
    } else {
        ESP_LOGI(TAG, "reload: active DDB -> %s", new_path.c_str());
    }
    return new_path;
}

std::vector<std::string> ddb_lookup_resolved_payloads() {
    std::lock_guard<std::mutex> lk(g.resolved_mu);
    std::vector<std::string> out;
    out.reserve(g.resolved.size());
    for (const auto& [id, payload] : g.resolved) out.push_back(payload);
    return out;
}

void ddb_lookup_request(std::string_view id) {
    if (!g.initialised || !g.req_queue) return;
    if (id.empty() || id.size() > 12) return;   // 6-hex IDs only; reject junk
    // Without a database every lookup is a miss, so the worker and its 8 KB of
    // internal RAM wait until there is one. The id stays unseen for later.
    {
        std::lock_guard<std::mutex> lk(g.path_mu);
        if (g.active_path.empty()) return;
    }
    if (!g.worker_started.exchange(true) &&
        xTaskCreate(&lookup_task, "ddb_lkp", kTaskStack,
                    nullptr, kTaskPrio, nullptr) != pdPASS) {
        ESP_LOGE(TAG, "xTaskCreate failed, lookup skipped");
        g.worker_started = false;
        return;
    }
    // Cheap dedup via the seen-set so the worker queue doesn't fill with
    // the same id every $PFLAA tick.
    {
        std::lock_guard<std::mutex> lk(g.seen_mu);
        if (g.seen.find(std::string(id)) != g.seen.end()) return;
        g.seen.emplace(id);
    }
    auto* req = new LookupRequest{std::string(id)};
    if (xQueueSend(g.req_queue, &req, 0) != pdPASS) {
        // Queue full — drop. The seen-set already recorded the id, so
        // we won't keep pounding on it; the user just doesn't get this
        // entry's name for this session.
        ESP_LOGW(TAG, "queue full, dropping lookup for id=%s", req->id.c_str());
        delete req;
    }
}

}  // namespace ws_server
