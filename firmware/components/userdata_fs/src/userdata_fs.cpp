#include "userdata_fs/userdata_fs.hpp"

#include <mutex>

#include "esp_littlefs.h"
#include "esp_log.h"

namespace userdata_fs {

namespace {

constexpr const char* TAG = "userdata_fs";

std::mutex g_mu;
bool       g_mounted = false;

}  // namespace

bool ensure_mounted() {
    std::lock_guard lock(g_mu);
    if (g_mounted) return true;

    esp_vfs_littlefs_conf_t conf = {};
    conf.base_path              = kBasePath;
    conf.partition_label        = kPartLabel;
    conf.format_if_mount_failed = true;
    conf.dont_mount             = false;
    const esp_err_t err = esp_vfs_littlefs_register(&conf);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "littlefs mount failed: %s", esp_err_to_name(err));
        return false;
    }
    g_mounted = true;
    ESP_LOGI(TAG, "userdata mounted at %s", kBasePath);
    return true;
}

bool mounted() {
    std::lock_guard lock(g_mu);
    return g_mounted;
}

bool partition_info(std::size_t* total_bytes, std::size_t* used_bytes) {
    if (!mounted()) return false;
    std::size_t total = 0, used = 0;
    if (esp_littlefs_info(kPartLabel, &total, &used) != ESP_OK) return false;
    if (total_bytes) *total_bytes = total;
    if (used_bytes)  *used_bytes  = used;
    return true;
}

}  // namespace userdata_fs
