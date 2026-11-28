#include "wp_store/wp_store.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <vector>

#include "esp_log.h"
#include "sd_store/sd_store.hpp"
#include "userdata_fs/userdata_fs.hpp"

namespace wp_store {

namespace {

constexpr const char* TAG       = "wp_store";
constexpr const char* kFileName = "library.cup";

std::mutex g_mu;

std::string final_path() {
    return std::string(userdata_fs::kBasePath) + "/" + kFileName;
}
std::string tmp_path() { return final_path() + ".tmp"; }

std::string read_file(const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return {};
    struct stat st{};
    std::string text;
    if (::stat(path.c_str(), &st) == 0 && st.st_size > 0) {
        text.resize(static_cast<std::size_t>(st.st_size));
        std::size_t got = std::fread(text.data(), 1, text.size(), f);
        text.resize(got);
    }
    std::fclose(f);
    return text;
}

// Internal helpers — assume g_mu is held by the caller. Prevent the prior
// TOCTOU window in add()/remove_by_name() where two concurrent edits would
// each list() (lock, release) → replace_all() (lock, release) and silently
// overwrite each other's change.
std::vector<telemetry::Waypoint> list_locked() {
    if (!userdata_fs::mounted()) return {};
    auto text = read_file(final_path());
    if (text.empty()) return {};
    auto r = telemetry::parse_cup(text);
    if (!r.has_value()) {
        ESP_LOGW(TAG, "library.cup parse error line %zu: %s",
                 r.error().line, r.error().reason.c_str());
        return {};
    }
    return std::move(r->waypoints);
}

bool replace_all_locked(std::span<const telemetry::Waypoint> wps) {
    if (!userdata_fs::mounted()) return false;
    if (wps.size() > kMaxWaypoints) {
        ESP_LOGW(TAG, "replace_all rejected: %zu > kMaxWaypoints", wps.size());
        return false;
    }

    std::vector<telemetry::Waypoint> copy(wps.begin(), wps.end());
    const std::string text = telemetry::serialize_cup(copy);

    const auto tmp = tmp_path();
    const auto fin = final_path();

    FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) {
        ESP_LOGE(TAG, "open %s failed", tmp.c_str());
        return false;
    }
    const std::size_t want = text.size();
    const std::size_t got  = std::fwrite(text.data(), 1, want, f);
    const int sync = std::fflush(f);
    const int closed = std::fclose(f);
    if (got != want || sync != 0 || closed != 0) {
        ESP_LOGE(TAG, "write %s failed (got=%zu want=%zu sync=%d close=%d)",
                 tmp.c_str(), got, want, sync, closed);
        std::remove(tmp.c_str());
        return false;
    }
    // POSIX rename() is atomic at the FS level on LittleFS.
    if (std::rename(tmp.c_str(), fin.c_str()) != 0) {
        ESP_LOGE(TAG, "rename %s -> %s failed", tmp.c_str(), fin.c_str());
        std::remove(tmp.c_str());
        return false;
    }
    ESP_LOGI(TAG, "library replaced: %zu waypoints, %zu bytes", wps.size(), text.size());
    return true;
}

}  // namespace

void init() {
    if (!userdata_fs::ensure_mounted()) {
        ESP_LOGE(TAG, "userdata_fs not available");
        return;
    }
    ESP_LOGI(TAG, "library has %zu waypoints", list().size());
}

Status status() {
    Status s;
    s.mounted = userdata_fs::mounted();
    if (s.mounted) {
        std::size_t total = 0, used = 0;
        if (userdata_fs::partition_info(&total, &used)) {
            s.partition_size = total;
            s.used_bytes     = used;
        }
        s.waypoint_count = list().size();
    }
    return s;
}

std::vector<telemetry::Waypoint> list() {
    std::lock_guard lock(g_mu);
    return list_locked();
}

bool replace_all(std::span<const telemetry::Waypoint> wps) {
    std::lock_guard lock(g_mu);
    return replace_all_locked(wps);
}

bool add(const telemetry::Waypoint& wp) {
    std::lock_guard lock(g_mu);
    auto cur = list_locked();
    if (cur.size() >= kMaxWaypoints) return false;
    cur.push_back(wp);
    return replace_all_locked(cur);
}

bool remove_by_name(const std::string& name) {
    std::lock_guard lock(g_mu);
    auto cur = list_locked();
    auto it = std::remove_if(cur.begin(), cur.end(),
                             [&](const telemetry::Waypoint& w){ return w.name == name; });
    if (it == cur.end()) return false;
    cur.erase(it, cur.end());
    return replace_all_locked(cur);
}

bool export_to_sd(std::string_view basename) {
    if (!sd_store::status().mounted) return false;
    const auto wps  = list();
    const auto text = telemetry::serialize_cup(wps);
    const std::vector<std::uint8_t> bytes(text.begin(), text.end());
    return sd_store::write_waypoints_library(bytes, basename);
}

}  // namespace wp_store
