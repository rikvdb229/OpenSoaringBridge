#include "task_store/task_store.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <vector>

#include "esp_log.h"
#include "sd_store/sd_store.hpp"
#include "telemetry/task.hpp"
#include "userdata_fs/userdata_fs.hpp"

namespace task_store {

namespace {

constexpr const char* TAG       = "task_store";
constexpr const char* kFileName = "tasks.json";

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
// TOCTOU window where add()/upsert()/remove_by_name() did list() (lock,
// release) → replace_all() (lock, release): two concurrent edits both saw
// the same baseline and one would silently overwrite the other's change.
std::vector<telemetry::Task> list_locked() {
    if (!userdata_fs::mounted()) return {};
    auto text = read_file(final_path());
    if (text.empty()) return {};
    auto r = telemetry::parse_tasks_json(text);
    if (!r.has_value()) {
        ESP_LOGW(TAG, "tasks.json parse error line %zu: %s",
                 r.error().line, r.error().reason.c_str());
        return {};
    }
    return std::move(*r);
}

bool replace_all_locked(std::span<const telemetry::Task> tasks) {
    if (!userdata_fs::mounted()) return false;
    if (tasks.size() > telemetry::kMaxTasks) {
        ESP_LOGW(TAG, "replace_all rejected: %zu > kMaxTasks", tasks.size());
        return false;
    }

    std::vector<telemetry::Task> copy(tasks.begin(), tasks.end());
    const std::string text = telemetry::serialize_tasks_json(copy);

    const auto tmp = tmp_path();
    const auto fin = final_path();

    FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) {
        ESP_LOGE(TAG, "open %s failed", tmp.c_str());
        return false;
    }
    const std::size_t want = text.size();
    const std::size_t got  = std::fwrite(text.data(), 1, want, f);
    const int sync   = std::fflush(f);
    const int closed = std::fclose(f);
    if (got != want || sync != 0 || closed != 0) {
        ESP_LOGE(TAG, "write %s failed (got=%zu want=%zu sync=%d close=%d)",
                 tmp.c_str(), got, want, sync, closed);
        std::remove(tmp.c_str());
        return false;
    }
    if (std::rename(tmp.c_str(), fin.c_str()) != 0) {
        ESP_LOGE(TAG, "rename %s -> %s failed", tmp.c_str(), fin.c_str());
        std::remove(tmp.c_str());
        return false;
    }
    ESP_LOGI(TAG, "library replaced: %zu tasks, %zu bytes", tasks.size(), text.size());
    return true;
}

}  // namespace

void init() {
    if (!userdata_fs::ensure_mounted()) {
        ESP_LOGE(TAG, "userdata_fs not available");
        return;
    }
    ESP_LOGI(TAG, "library has %zu tasks", list().size());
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
        s.task_count = list().size();
    }
    return s;
}

std::vector<telemetry::Task> list() {
    std::lock_guard lock(g_mu);
    return list_locked();
}

bool replace_all(std::span<const telemetry::Task> tasks) {
    std::lock_guard lock(g_mu);
    return replace_all_locked(tasks);
}

bool add(const telemetry::Task& t) {
    std::lock_guard lock(g_mu);
    auto cur = list_locked();
    if (cur.size() >= telemetry::kMaxTasks) return false;
    if (std::any_of(cur.begin(), cur.end(),
                    [&](const telemetry::Task& q){ return q.name == t.name; })) {
        return false;
    }
    cur.push_back(t);
    return replace_all_locked(cur);
}

bool upsert(const telemetry::Task& t) {
    std::lock_guard lock(g_mu);
    auto cur = list_locked();
    auto it = std::find_if(cur.begin(), cur.end(),
                           [&](const telemetry::Task& q){ return q.name == t.name; });
    if (it != cur.end()) {
        *it = t;
    } else {
        if (cur.size() >= telemetry::kMaxTasks) return false;
        cur.push_back(t);
    }
    return replace_all_locked(cur);
}

bool remove_by_name(const std::string& name) {
    std::lock_guard lock(g_mu);
    auto cur = list_locked();
    auto it = std::remove_if(cur.begin(), cur.end(),
                             [&](const telemetry::Task& q){ return q.name == name; });
    if (it == cur.end()) return false;
    cur.erase(it, cur.end());
    return replace_all_locked(cur);
}

bool export_to_sd(std::string_view basename) {
    if (!sd_store::status().mounted) return false;
    const auto tasks = list();
    const auto text  = telemetry::serialize_tasks_json(tasks);
    const std::vector<std::uint8_t> bytes(text.begin(), text.end());
    return sd_store::write_tasks_library(bytes, basename);
}

}  // namespace task_store
