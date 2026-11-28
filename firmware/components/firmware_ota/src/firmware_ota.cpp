#include "firmware_ota/firmware_ota.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <span>
#include <sys/stat.h>
#include <string>
#include <vector>

#include <esp_app_desc.h>
#include <esp_log.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "board_ui/board_ui.hpp"
#include "config_store/config_store.hpp"
#include "sd_store/sd_store.hpp"

namespace firmware_ota {

namespace {

constexpr char TAG[] = "fw_ota";

// Magic byte at the start of a flashable ESP image (cf. esp_image_format.h).
constexpr std::uint8_t  IMAGE_MAGIC_BYTE = 0xE9;
// Magic word at the start of an esp_app_desc_t (cf. esp_app_desc.h).
constexpr std::uint32_t APP_DESC_MAGIC   = 0xABCD5432;
// app_desc lives just after the image header (24 B) + first segment header (8 B).
constexpr std::size_t   APP_DESC_OFFSET  = 32;
constexpr std::size_t   PROBE_NEEDED     = APP_DESC_OFFSET + sizeof(esp_app_desc_t);
constexpr std::size_t   CHUNK            = 4096;

void copy_app_desc_into(StreamResult& out, const esp_app_desc_t& d) {
    // Project name + version are bounded char arrays; safe to construct
    // a std::string with explicit length to handle non-NUL-terminated edges.
    out.project_name.assign(d.project_name,
                            ::strnlen(d.project_name, sizeof(d.project_name)));
    out.version.assign(d.version,
                       ::strnlen(d.version, sizeof(d.version)));
    std::memcpy(out.sha256.data(), d.app_elf_sha256, 32);
}

// Extract the embedded esp_app_desc_t from a fully-buffered probe and
// validate magic byte + matching project_name. On failure, sets `result.error`
// and returns false.
bool validate_probe(const std::vector<std::uint8_t>& probe, StreamResult& result) {
    if (probe.size() < PROBE_NEEDED) {
        result.error = "image truncated before app descriptor";
        return false;
    }
    if (probe[0] != IMAGE_MAGIC_BYTE) {
        result.error = "not an ESP image (magic byte mismatch)";
        return false;
    }
    const auto* d = reinterpret_cast<const esp_app_desc_t*>(probe.data() + APP_DESC_OFFSET);
    if (d->magic_word != APP_DESC_MAGIC) {
        result.error = "no app descriptor in image";
        return false;
    }
    const esp_app_desc_t* mine = esp_app_get_description();
    if (!mine || std::strncmp(d->project_name, mine->project_name,
                              sizeof(d->project_name)) != 0) {
        char msg[160];
        std::snprintf(msg, sizeof(msg),
                      "image is for project '%.*s', this is '%s'",
                      static_cast<int>(sizeof(d->project_name)),
                      d->project_name,
                      mine ? mine->project_name : "?");
        result.error = msg;
        // Still populate the descriptor so the caller can log the offending
        // project name.
        copy_app_desc_into(result, *d);
        return false;
    }
    copy_app_desc_into(result, *d);
    return true;
}

}  // namespace

StreamResult flash_from_stream(int total_bytes, ChunkReader read) {
    StreamResult r;
    if (total_bytes <= 0) {
        r.error = "empty stream";
        return r;
    }
    const esp_partition_t* update = esp_ota_get_next_update_partition(nullptr);
    if (!update) {
        r.error = "no OTA partition";
        return r;
    }
    if (static_cast<std::uint32_t>(total_bytes) > update->size) {
        r.error = "image exceeds OTA slot";
        return r;
    }

    board_ui::BusyGuard busy;   // green flickers: do not switch off
    esp_ota_handle_t handle = 0;
    esp_err_t err = esp_ota_begin(update, OTA_WITH_SEQUENTIAL_WRITES, &handle);
    if (err != ESP_OK) {
        char msg[64];
        std::snprintf(msg, sizeof(msg), "ota_begin err=0x%x", err);
        r.error = msg;
        return r;
    }

    std::vector<std::uint8_t> buf(CHUNK);
    std::vector<std::uint8_t> probe;
    probe.reserve(PROBE_NEEDED);
    int  received  = 0;
    bool validated = false;

    // Phase 1: front-load until we have enough bytes for the app descriptor,
    // then validate before committing the rest of the stream. Catches a
    // wrong-project upload in ~32 bytes instead of after a 12 s flash.
    while (!validated && received < total_bytes) {
        const int want = std::min<int>(CHUNK, total_bytes - received);
        const int n    = read(buf.data(), static_cast<std::size_t>(want));
        if (n <= 0) {
            esp_ota_abort(handle);
            r.error = (n < 0) ? "read error mid-probe" : "EOF before app_desc";
            r.bytes_written = received;
            return r;
        }
        received += n;
        probe.insert(probe.end(), buf.begin(), buf.begin() + n);
        if (probe.size() < PROBE_NEEDED) continue;

        if (!validate_probe(probe, r)) {
            esp_ota_abort(handle);
            r.bytes_written = received;
            return r;
        }
        ESP_LOGI(TAG, "OTA image valid: project='%s' version='%s' size=%d",
                 r.project_name.c_str(), r.version.c_str(), total_bytes);

        err = esp_ota_write(handle, probe.data(), probe.size());
        if (err != ESP_OK) {
            esp_ota_abort(handle);
            char msg[64];
            std::snprintf(msg, sizeof(msg), "ota_write (probe) err=0x%x", err);
            r.error = msg;
            r.bytes_written = received;
            return r;
        }
        probe.clear();
        probe.shrink_to_fit();
        validated = true;
    }

    // Phase 2: stream the rest now that the project name has matched.
    while (received < total_bytes) {
        const int want = std::min<int>(CHUNK, total_bytes - received);
        const int n    = read(buf.data(), static_cast<std::size_t>(want));
        if (n <= 0) {
            esp_ota_abort(handle);
            r.error = (n < 0) ? "read error mid-stream" : "EOF before end-of-image";
            r.bytes_written = received;
            return r;
        }
        err = esp_ota_write(handle, buf.data(), static_cast<std::size_t>(n));
        if (err != ESP_OK) {
            esp_ota_abort(handle);
            char msg[64];
            std::snprintf(msg, sizeof(msg), "ota_write err=0x%x at %d/%d",
                          err, received, total_bytes);
            r.error = msg;
            r.bytes_written = received;
            return r;
        }
        received += n;
    }

    err = esp_ota_end(handle);
    if (err != ESP_OK) {
        char msg[128];
        // ESP_ERR_OTA_VALIDATE_FAILED covers a damaged file and, since signed
        // updates (sdkconfig.defaults), a file not signed with the key of the
        // running firmware.
        std::snprintf(msg, sizeof(msg), "%s (ota_end err=0x%x)",
                      err == ESP_ERR_OTA_VALIDATE_FAILED
                          ? "file rejected: damaged, or not signed with this unit's release key"
                          : "image rejected", err);
        r.error = msg;
        r.bytes_written = received;
        return r;
    }
    err = esp_ota_set_boot_partition(update);
    if (err != ESP_OK) {
        char msg[80];
        std::snprintf(msg, sizeof(msg), "set_boot_partition err=0x%x", err);
        r.error = msg;
        r.bytes_written = received;
        return r;
    }

    r.ok = true;
    r.bytes_written = received;
    ESP_LOGW(TAG, "OTA wrote %d B to %s; caller should esp_restart()",
             received, update->label);
    return r;
}

StreamResult flash_from_sd_file(const std::string& path) {
    StreamResult r;
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) {
        r.error = "fopen failed";
        return r;
    }
    if (std::fseek(fp, 0, SEEK_END) != 0) {
        std::fclose(fp);
        r.error = "fseek end failed";
        return r;
    }
    const long sz = std::ftell(fp);
    if (sz <= 0 || std::fseek(fp, 0, SEEK_SET) != 0) {
        std::fclose(fp);
        r.error = "ftell / rewind failed";
        return r;
    }
    auto reader = [fp](std::uint8_t* dst, std::size_t want) -> int {
        const std::size_t got = std::fread(dst, 1, want, fp);
        if (got == 0 && std::ferror(fp)) return -1;
        return static_cast<int>(got);
    };
    r = flash_from_stream(static_cast<int>(sz), reader);
    std::fclose(fp);
    return r;
}

bool read_app_desc(const std::string& path,
                   std::string&                  project,
                   std::string&                  version,
                   std::array<std::uint8_t, 32>& sha256,
                   std::string*                  err) {
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) { if (err) *err = "fopen"; return false; }
    std::array<std::uint8_t, PROBE_NEEDED> buf{};
    const std::size_t got = std::fread(buf.data(), 1, buf.size(), fp);
    std::fclose(fp);
    if (got < PROBE_NEEDED) { if (err) *err = "short read"; return false; }
    if (buf[0] != IMAGE_MAGIC_BYTE) { if (err) *err = "magic byte mismatch"; return false; }
    const auto* d = reinterpret_cast<const esp_app_desc_t*>(buf.data() + APP_DESC_OFFSET);
    if (d->magic_word != APP_DESC_MAGIC) { if (err) *err = "no app_desc"; return false; }
    const esp_app_desc_t* mine = esp_app_get_description();
    if (!mine) { if (err) *err = "no running app_desc"; return false; }
    if (std::strncmp(d->project_name, mine->project_name,
                     sizeof(d->project_name)) != 0) {
        if (err) {
            char m[160];
            std::snprintf(m, sizeof(m), "project '%.*s' != '%s'",
                          static_cast<int>(sizeof(d->project_name)),
                          d->project_name, mine->project_name);
            *err = m;
        }
        return false;
    }
    project.assign(d->project_name, ::strnlen(d->project_name, sizeof(d->project_name)));
    version.assign(d->version,      ::strnlen(d->version,      sizeof(d->version)));
    std::memcpy(sha256.data(), d->app_elf_sha256, 32);
    return true;
}

bool matches_running_image(const std::array<std::uint8_t, 32>& sha256) {
    const esp_app_desc_t* mine = esp_app_get_description();
    if (!mine) return false;
    return std::memcmp(sha256.data(), mine->app_elf_sha256, 32) == 0;
}

std::string short_sha_tag(const std::array<std::uint8_t, 32>& sha256) {
    char buf[9];
    std::snprintf(buf, sizeof(buf), "%02x%02x%02x%02x",
                  sha256[0], sha256[1], sha256[2], sha256[3]);
    return std::string(buf, 8);
}

void log_event(const std::string& line) {
    // The image may have come from the card's root, with no firmware folder
    // yet; the log lives there regardless.
    mkdir(kSdFirmwareDir, 0775);
    FILE* fp = std::fopen(kSdFlashLogPath, "ab");
    if (!fp) {
        ESP_LOGI(TAG, "flash.log open failed (SD missing or dir absent)");
        return;
    }
    // No RTC on the bridge, so log uptime in seconds since boot. Pilots
    // ordering attempts use the file's mtime + entry order for absolute
    // timing.
    const std::int64_t up_us = esp_timer_get_time();
    char prefix[40];
    std::snprintf(prefix, sizeof(prefix), "[+%lld.%03llds] ",
                  static_cast<long long>(up_us / 1000000),
                  static_cast<long long>((up_us / 1000) % 1000));
    std::fwrite(prefix, 1, std::strlen(prefix), fp);
    std::fwrite(line.data(), 1, line.size(), fp);
    std::fputc('\n', fp);
    std::fclose(fp);
}

namespace {

// Rename foo.bin -> foo.<sha8>.flashed inside the SD firmware dir. Best-
// effort; logs and returns false on failure so the boot flow can keep
// going. Even if the rename fails, the NVS sha cache prevents re-attempt.
bool rename_to_flashed(const std::string& path,
                       const std::array<std::uint8_t, 32>& sha) {
    // Build "<dir>/<basename without .bin>.<sha8>.flashed"
    const auto slash = path.find_last_of('/');
    const auto dot   = path.find_last_of('.');
    if (dot == std::string::npos || dot < slash) return false;
    std::string stem = path.substr(0, dot);
    std::string out  = stem + "." + short_sha_tag(sha) + ".flashed";
    if (std::rename(path.c_str(), out.c_str()) != 0) {
        ESP_LOGW(TAG, "rename %s -> %s failed", path.c_str(), out.c_str());
        return false;
    }
    ESP_LOGI(TAG, "renamed %s -> %s", path.c_str(), out.c_str());
    return true;
}

}  // namespace

StreamResult apply_sd_file(const std::string& path) {
    // Read app_desc first so we always have the sha256 in the result, even
    // when the streaming flash itself fails partway.
    StreamResult prelim;
    std::string err;
    if (!read_app_desc(path, prelim.project_name, prelim.version,
                       prelim.sha256, &err)) {
        prelim.error = err;
        log_event(std::string("REJECTED ") + path + " : " + err);
        return prelim;
    }
    // Idempotency guard: same sha as running OR same sha as last attempted
    // (which probably rolled back) → no-op.
    if (matches_running_image(prelim.sha256)) {
        prelim.ok = true;       // nothing-to-do is success
        prelim.error = "already running this image";
        return prelim;
    }
    std::array<std::uint8_t, 32> last_attempt{};
    if (config_store::load_last_sd_attempt_sha256(last_attempt) &&
        last_attempt == prelim.sha256) {
        prelim.error = "already attempted on a previous boot — skipping";
        log_event(std::string("SKIP-RETRY ") + path + " sha=" + short_sha_tag(prelim.sha256));
        return prelim;
    }

    // Cache the sha BEFORE the actual write so a boot crash mid-flash still
    // leaves the marker set; otherwise we'd loop on the broken file.
    config_store::save_last_sd_attempt_sha256(prelim.sha256);

    auto r = flash_from_sd_file(path);
    if (!r.ok) {
        log_event(std::string("FAIL ") + path + " : " + r.error +
                  " sha=" + short_sha_tag(prelim.sha256));
        return r;
    }

    rename_to_flashed(path, r.sha256);
    log_event(std::string("OK ") + path + " sha=" + short_sha_tag(r.sha256) +
              " bytes=" + std::to_string(r.bytes_written));
    return r;
}

std::vector<std::string> list_sd_images() {
    std::vector<std::string> out;
    if (!sd_store::status().mounted) return out;
    const std::string exts[] = {".bin"};
    for (const char* dir : {"firmware", ""}) {
        auto files = sd_store::list_dir(dir, std::span<const std::string>(exts));
        // Deterministic order so two candidates resolve consistently across
        // reboots; the firmware folder first, then the root.
        std::sort(files.begin(), files.end());
        for (auto& f : files) out.push_back(*dir ? std::string(dir) + "/" + f : f);
    }
    return out;
}

void scan_and_flash_on_boot() {
    if (!sd_store::status().mounted) {
        ESP_LOGI(TAG, "SD not mounted — skipping boot scan");
        return;
    }
    const auto files = list_sd_images();
    if (files.empty()) {
        ESP_LOGI(TAG, "no .bin in the SD root or /firmware — skipping boot scan");
        return;
    }

    for (const auto& fname : files) {
        std::string full = std::string("/sdcard/") + fname;
        auto r = apply_sd_file(full);
        if (r.ok && r.bytes_written > 0) {
            ESP_LOGW(TAG, "OTA from SD complete (%s) — restarting in 1 s",
                     fname.c_str());
            // Brief pause so the log line + flash.log write actually flush.
            vTaskDelay(pdMS_TO_TICKS(1000));
            esp_restart();
        }
        // r.ok with bytes_written==0 means "no-op" (already running / already
        // attempted). r.ok==false means a real failure was logged. Either
        // way, fall through to the next candidate.
    }
}

}  // namespace firmware_ota
