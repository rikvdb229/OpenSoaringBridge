#include "sd_store/sd_store.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <sys/stat.h>

#include <esp_log.h>
#include <sdkconfig.h>

#if CONFIG_CFB_SD_ENABLE
#include <driver/gpio.h>
#if CONFIG_CFB_SD_DRIVER_SPI
#include <driver/sdspi_host.h>
#include <driver/spi_common.h>
#elif CONFIG_CFB_SD_DRIVER_SDMMC
#include <driver/sdmmc_host.h>
#endif
#include <esp_vfs_fat.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <sdmmc_cmd.h>
#include <ff.h>
#endif

namespace sd_store {

namespace {

constexpr char TAG[] = "sd_store";

#if CONFIG_CFB_SD_ENABLE
// Both drivers share the v2 pin map (the fabbed-PCB layout). On the
// dev board the SD breakout is rewired to these same pins and runs in
// SPI mode (CFB_SD_DRIVER_SPI); the fabbed board adds D1/D2 + pull-ups
// and runs in SDMMC mode (CFB_SD_DRIVER_SDMMC). SDMMC names map onto
// SPI signals as: CMD=MOSI, D0=MISO, D3=CS.
constexpr gpio_num_t SD_CD_PIN   = GPIO_NUM_18;
constexpr gpio_num_t SD_CLK_PIN  = GPIO_NUM_7;
#if CONFIG_CFB_SD_DRIVER_SPI
constexpr gpio_num_t SD_MOSI_PIN = GPIO_NUM_15;  // = SDMMC CMD
constexpr gpio_num_t SD_MISO_PIN = GPIO_NUM_6;   // = SDMMC D0
constexpr gpio_num_t SD_CS_PIN   = GPIO_NUM_16;  // = SDMMC D3
#elif CONFIG_CFB_SD_DRIVER_SDMMC
constexpr gpio_num_t SD_CMD_PIN  = GPIO_NUM_15;
constexpr gpio_num_t SD_D0_PIN   = GPIO_NUM_6;
constexpr gpio_num_t SD_D1_PIN   = GPIO_NUM_5;
constexpr gpio_num_t SD_D2_PIN   = GPIO_NUM_17;
constexpr gpio_num_t SD_D3_PIN   = GPIO_NUM_16;
#endif
constexpr char MOUNT_POINT[]     = "/sdcard";
constexpr char IGC_DIR[]         = "/sdcard/igc";

sdmmc_card_t*    g_card             = nullptr;
#if CONFIG_CFB_SD_DRIVER_SPI
bool             g_spi_init         = false;
#endif
bool             g_mounted          = false;
std::uint64_t    g_size             = 0;
std::uint64_t    g_free             = 0;
std::string      g_fs_error;
esp_err_t        g_last_mount_err   = ESP_OK;  // throttle identical-error log spam

// Returns false when the SPI/FATFS link looks dead (card pulled, brownout, etc.)
// — caller should unmount + reset state. Returns true on success.
//
// Note: FatFs caches the free-cluster count in FATFS->free_clst after the
// first call; subsequent calls return the cached number with no SPI
// traffic. Acceptable for our use case because free space only changes on
// IGC writes; the next f_getfree after a write is cheap (still cached) but
// stale until we explicitly invalidate. Liveness detection uses
// ping_card() instead — see refresh().
bool compute_free_space() {
    FATFS*   fs    = nullptr;
    DWORD    fcl   = 0;
    const FRESULT r = f_getfree("0:", &fcl, &fs);
    if (r != FR_OK) return false;
    if (fs != nullptr) {
        g_free = static_cast<std::uint64_t>(fcl) * fs->csize * 512;
    }
    return true;
}

// CMD13 (SEND_STATUS) round-trip — the canonical "is the card responsive?"
// probe. ~one-byte SPI command, returns ESP_OK on success or ESP_ERR_TIMEOUT
// when the card is gone (and ESP_ERR_INVALID_RESPONSE for other faults).
bool ping_card() {
    if (g_card == nullptr) return false;
    return sdmmc_get_status(g_card) == ESP_OK;
}

void try_mount() {
#if CONFIG_CFB_SD_DRIVER_SPI
    if (!g_spi_init) {
        spi_bus_config_t bus_cfg = {};
        bus_cfg.mosi_io_num     = SD_MOSI_PIN;
        bus_cfg.miso_io_num     = SD_MISO_PIN;
        bus_cfg.sclk_io_num     = SD_CLK_PIN;
        bus_cfg.quadwp_io_num   = -1;
        bus_cfg.quadhd_io_num   = -1;
        bus_cfg.max_transfer_sz = 4096;
        const esp_err_t err = spi_bus_initialize(SPI2_HOST, &bus_cfg, SDSPI_DEFAULT_DMA);
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "spi_bus_initialize err=0x%x", err);
            g_fs_error = buf;
            ESP_LOGW(TAG, "%s", g_fs_error.c_str());
            return;
        }
        g_spi_init = true;
    }

    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot         = SPI2_HOST;

    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.gpio_cs  = SD_CS_PIN;
    slot.host_id  = static_cast<spi_host_device_t>(host.slot);
#elif CONFIG_CFB_SD_DRIVER_SDMMC
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot         = SDMMC_HOST_SLOT_1;
    host.max_freq_khz = SDMMC_FREQ_HIGHSPEED;

    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.clk   = SD_CLK_PIN;
    slot.cmd   = SD_CMD_PIN;
    slot.d0    = SD_D0_PIN;
#if CONFIG_CFB_SD_BUS_WIDTH == 4
    slot.d1    = SD_D1_PIN;
    slot.d2    = SD_D2_PIN;
    slot.d3    = SD_D3_PIN;
    slot.width = 4;
#else
    slot.d3    = SD_D3_PIN;
    slot.width = 1;
#endif
    slot.cd    = SDMMC_SLOT_NO_CD;  // we poll SD_CD_PIN ourselves via watchdog
    slot.flags = SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
#endif

    esp_vfs_fat_sdmmc_mount_config_t mount_cfg = {};
    mount_cfg.format_if_mount_failed = false;
    mount_cfg.max_files              = 4;
    mount_cfg.allocation_unit_size   = 16 * 1024;

    sdmmc_card_t* card  = nullptr;
#if CONFIG_CFB_SD_DRIVER_SPI
    const esp_err_t err = esp_vfs_fat_sdspi_mount(MOUNT_POINT, &host, &slot,
                                                  &mount_cfg, &card);
#elif CONFIG_CFB_SD_DRIVER_SDMMC
    const esp_err_t err = esp_vfs_fat_sdmmc_mount(MOUNT_POINT, &host, &slot,
                                                  &mount_cfg, &card);
#endif
    if (err != ESP_OK) {
        // ESP_ERR_TIMEOUT during mount = no card in the slot. That's a
        // normal idle condition (we ping every 2 s while waiting for a
        // card to appear), not a fault. Keep g_fs_error blank so the
        // portal renders a clean "no card" instead of a scary
        // mount-failed message.
        if (err == ESP_ERR_TIMEOUT) {
            g_fs_error.clear();
            g_last_mount_err = err;
            return;
        }
        char buf[64];
        std::snprintf(buf, sizeof(buf), "sd_mount err=0x%x", err);
        g_fs_error = buf;
        if (err != g_last_mount_err) {  // suppress 2-Hz spam while the same error keeps firing
            ESP_LOGW(TAG, "%s", g_fs_error.c_str());
            g_last_mount_err = err;
        }
        return;
    }

    g_card     = card;
    g_mounted  = true;
    g_fs_error.clear();
    g_last_mount_err = ESP_OK;
    g_size = static_cast<std::uint64_t>(card->csd.capacity) * card->csd.sector_size;
    compute_free_space();

    // Create the IGC directory; ignore EEXIST.
    if (mkdir(IGC_DIR, 0755) != 0 && errno != EEXIST) {
        ESP_LOGW(TAG, "mkdir(%s) errno=%d (non-fatal)", IGC_DIR, errno);
    }

    ESP_LOGI(TAG, "mounted %s: %llu MB total, %llu MB free",
             MOUNT_POINT,
             g_size / (1024ULL * 1024),
             g_free / (1024ULL * 1024));
}

void unmount_card() {
    if (!g_mounted) return;
    esp_vfs_fat_sdcard_unmount(MOUNT_POINT, g_card);
    g_card    = nullptr;
    g_mounted = false;
    g_size = g_free = 0;
    ESP_LOGW(TAG, "unmounted %s (card removed or error)", MOUNT_POINT);
}

void watchdog_task(void*) {
    while (true) {
        refresh();
        // 2 s is short enough for a responsive hot-swap UX, long enough that
        // the card-detect debouncing is irrelevant.
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}
#endif  // CONFIG_CFB_SD_ENABLE

}  // namespace

void init() {
#if CONFIG_CFB_SD_ENABLE
    // IDF's vfs_fat_sdmmc layer ESP_LOGEs on every failed mount attempt;
    // we poll for a card every 2 s while the slot is empty, which would
    // otherwise produce a steady stream of error noise that drowns the
    // serial monitor. Silence it; /api/sd/status.fs_error is the
    // canonical pilot-facing signal for filesystem trouble.
    esp_log_level_set("vfs_fat_sdmmc", ESP_LOG_NONE);
    esp_log_level_set("sdspi_transaction", ESP_LOG_WARN);
    // CD pin is configured for diagnostics only (status().cd_low is
    // reported to the portal). It is NOT leading: even if CD reads
    // "no card" the watchdog still attempts CMD13 every tick — some
    // SD breakouts have no CD switch (breadboard wiring), and the
    // production board's CD has had its own quirks. The card itself
    // is the source of truth via SPI/SDMMC liveness.
    gpio_config_t io = {};
    io.pin_bit_mask = 1ULL << SD_CD_PIN;
    io.mode         = GPIO_MODE_INPUT;
    io.pull_up_en   = GPIO_PULLUP_ENABLE;
    io.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io.intr_type    = GPIO_INTR_DISABLE;
    ESP_ERROR_CHECK(gpio_config(&io));
    refresh();
    xTaskCreate(&watchdog_task, "sd_watch", 4096, nullptr, 3, nullptr);
    ESP_LOGI(TAG, "SD enabled — watchdog task up");
#else
    ESP_LOGI(TAG, "SD disabled at compile time (CONFIG_CFB_SD_ENABLE=n)");
#endif
}

void refresh() {
#if CONFIG_CFB_SD_ENABLE
    // Card-presence is determined by SPI/SDMMC liveness, not by the CD
    // pin. CMD13 (ping) either succeeds (card present and OK) or times
    // out / errors (card removed or wedged), so a hot-removal is
    // detected within one watchdog tick. f_getfree can't serve as the
    // liveness probe because FatFs caches free_clst — no SPI traffic,
    // no card signal.
    if (g_mounted) {
        if (!ping_card()) {
            ESP_LOGW(TAG, "card I/O error — assumed removed, unmounting");
            unmount_card();
        } else {
            compute_free_space();
        }
    } else {
        try_mount();
    }
#endif
}

Status status() {
    Status s;
#if CONFIG_CFB_SD_ENABLE
    s.cd_low     = (gpio_get_level(SD_CD_PIN) == 0);
    s.mounted    = g_mounted;
    s.size_bytes = g_size;
    s.free_bytes = g_free;
    s.fs_error   = g_fs_error;
#endif
    return s;
}

bool append_igc(const std::string& filename,
                std::span<const std::uint8_t> bytes) {
#if CONFIG_CFB_SD_ENABLE
    if (!g_mounted) return false;
    std::string full(IGC_DIR);
    full.push_back('/');
    full.append(filename);
    FILE* fp = std::fopen(full.c_str(), "ab");
    if (!fp) {
        ESP_LOGW(TAG, "fopen(%s) failed errno=%d", full.c_str(), errno);
        return false;
    }
    const std::size_t n = std::fwrite(bytes.data(), 1, bytes.size(), fp);
    std::fclose(fp);
    if (n != bytes.size()) {
        ESP_LOGW(TAG, "short write to %s (%zu/%zu)", full.c_str(), n, bytes.size());
        return false;
    }
    return true;
#else
    (void)filename; (void)bytes;
    return false;
#endif
}

std::vector<std::string> list_igc() {
    std::vector<std::string> out;
#if CONFIG_CFB_SD_ENABLE
    if (!g_mounted) return out;
    DIR* d = opendir(IGC_DIR);
    if (!d) return out;
    while (auto* e = readdir(d)) {
        if (e->d_type == DT_REG) out.emplace_back(e->d_name);
    }
    closedir(d);
#endif
    return out;
}

std::uint64_t igc_size(const std::string& filename) {
#if CONFIG_CFB_SD_ENABLE
    if (!g_mounted) return 0;
    std::string full(IGC_DIR);
    full.push_back('/');
    full.append(filename);
    struct stat st{};
    if (stat(full.c_str(), &st) != 0) return 0;
    return static_cast<std::uint64_t>(st.st_size);
#else
    (void)filename;
    return 0;
#endif
}

bool read_igc(const std::string& filename, std::string& out) {
#if CONFIG_CFB_SD_ENABLE
    if (!g_mounted) return false;
    std::string full(IGC_DIR);
    full.push_back('/');
    full.append(filename);
    FILE* fp = std::fopen(full.c_str(), "rb");
    if (!fp) return false;
    if (std::fseek(fp, 0, SEEK_END) != 0) { std::fclose(fp); return false; }
    const long sz = std::ftell(fp);
    if (sz < 0 || std::fseek(fp, 0, SEEK_SET) != 0) { std::fclose(fp); return false; }
    out.resize(static_cast<std::size_t>(sz));
    const std::size_t n = std::fread(out.data(), 1,
                                     static_cast<std::size_t>(sz), fp);
    std::fclose(fp);
    return n == static_cast<std::size_t>(sz);
#else
    (void)filename; (void)out;
    return false;
#endif
}

bool stream_igc(const std::string& filename,
                const std::function<bool(std::span<const std::uint8_t>)>& on_chunk,
                std::size_t chunk_size) {
#if CONFIG_CFB_SD_ENABLE
    if (!g_mounted) return false;
    if (chunk_size == 0) chunk_size = 4096;
    std::string full(IGC_DIR);
    full.push_back('/');
    full.append(filename);
    FILE* fp = std::fopen(full.c_str(), "rb");
    if (!fp) return false;
    std::vector<std::uint8_t> buf(chunk_size);
    bool ok = true;
    while (true) {
        const std::size_t got = std::fread(buf.data(), 1, buf.size(), fp);
        if (got == 0) {
            // ferror distinguishes EOF (clean termination) from a real error.
            if (std::ferror(fp)) ok = false;
            break;
        }
        if (!on_chunk(std::span<const std::uint8_t>(buf.data(), got))) {
            ok = false;
            break;
        }
        if (got < buf.size()) {
            // Short read at EOF — fread won't return more next call, so
            // bail now to avoid a redundant zero-byte read.
            if (std::ferror(fp)) ok = false;
            break;
        }
    }
    std::fclose(fp);
    return ok;
#else
    (void)filename; (void)on_chunk; (void)chunk_size;
    return false;
#endif
}

bool delete_igc(const std::string& filename) {
#if CONFIG_CFB_SD_ENABLE
    if (!g_mounted) return false;
    std::string full(IGC_DIR);
    full.push_back('/');
    full.append(filename);
    return std::remove(full.c_str()) == 0;
#else
    (void)filename;
    return false;
#endif
}

bool igc_files_equal(const std::string& a, const std::string& b) {
#if CONFIG_CFB_SD_ENABLE
    if (!g_mounted) return false;
    const std::string fa = std::string(IGC_DIR) + "/" + a;
    const std::string fb = std::string(IGC_DIR) + "/" + b;
    FILE* pa = std::fopen(fa.c_str(), "rb");
    if (!pa) return false;
    FILE* pb = std::fopen(fb.c_str(), "rb");
    if (!pb) { std::fclose(pa); return false; }
    bool same = true;
    std::array<std::uint8_t, 512> ba{}, bb{};
    while (same) {
        const std::size_t na = std::fread(ba.data(), 1, ba.size(), pa);
        const std::size_t nb = std::fread(bb.data(), 1, bb.size(), pb);
        if (na != nb || std::memcmp(ba.data(), bb.data(), na) != 0) same = false;
        if (na < ba.size()) {
            if (std::ferror(pa) || std::ferror(pb)) same = false;
            break;
        }
    }
    std::fclose(pa);
    std::fclose(pb);
    return same;
#else
    (void)a; (void)b;
    return false;
#endif
}

bool rename_igc(const std::string& from, const std::string& to) {
#if CONFIG_CFB_SD_ENABLE
    if (!g_mounted) return false;
    std::string from_full(IGC_DIR);
    from_full.push_back('/');
    from_full.append(from);
    std::string to_full(IGC_DIR);
    to_full.push_back('/');
    to_full.append(to);
    if (std::rename(from_full.c_str(), to_full.c_str()) != 0) {
        ESP_LOGW(TAG, "rename(%s -> %s) failed errno=%d",
                 from_full.c_str(), to_full.c_str(), errno);
        return false;
    }
    return true;
#else
    (void)from; (void)to;
    return false;
#endif
}

namespace {
#if CONFIG_CFB_SD_ENABLE
constexpr char WAYPOINTS_DIR[] = "/sdcard/waypoints";
constexpr char PILOTS_DIR[]    = "/sdcard/pilots";
constexpr char TASKS_DIR[]     = "/sdcard/tasks";

// Lowercases a copy of `s` for case-insensitive extension match.
std::string ascii_lower(std::string s) {
    for (auto& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    }
    return s;
}

// Ensures /sdcard/<subdir> exists. mkdir failure is logged but not fatal —
// caller's subsequent fopen will surface the real error.
void ensure_subdir(const std::string& subdir) {
    std::string path = "/sdcard/";
    path.append(subdir);
    struct stat st{};
    if (stat(path.c_str(), &st) == 0) return;
    if (mkdir(path.c_str(), 0777) != 0 && errno != EEXIST) {
        ESP_LOGW(TAG, "mkdir(%s) failed errno=%d", path.c_str(), errno);
    }
}
#endif
}  // namespace

std::vector<std::string> list_dir(const std::string& subdir,
                                  std::span<const std::string> exts) {
    std::vector<std::string> out;
#if CONFIG_CFB_SD_ENABLE
    if (!g_mounted) return out;
    std::string path = "/sdcard/";
    path.append(subdir);
    DIR* d = opendir(path.c_str());
    if (!d) return out;
    while (auto* e = readdir(d)) {
        if (e->d_type != DT_REG) continue;
        std::string name = e->d_name;
        std::string lower = ascii_lower(name);
        for (const auto& ext : exts) {
            if (lower.size() >= ext.size() &&
                lower.compare(lower.size() - ext.size(), ext.size(), ext) == 0) {
                out.push_back(std::move(name));
                break;
            }
        }
    }
    closedir(d);
#else
    (void)subdir; (void)exts;
#endif
    return out;
}

bool read_waypoints_file(const std::string& filename, std::string& out) {
#if CONFIG_CFB_SD_ENABLE
    if (!g_mounted) return false;
    std::string full(WAYPOINTS_DIR);
    full.push_back('/');
    full.append(filename);
    FILE* fp = std::fopen(full.c_str(), "rb");
    if (!fp) return false;
    if (std::fseek(fp, 0, SEEK_END) != 0) { std::fclose(fp); return false; }
    const long sz = std::ftell(fp);
    if (sz < 0 || std::fseek(fp, 0, SEEK_SET) != 0) { std::fclose(fp); return false; }
    out.resize(static_cast<std::size_t>(sz));
    const std::size_t n = std::fread(out.data(), 1,
                                     static_cast<std::size_t>(sz), fp);
    std::fclose(fp);
    return n == static_cast<std::size_t>(sz);
#else
    (void)filename; (void)out;
    return false;
#endif
}

bool write_waypoints_library(std::span<const std::uint8_t> bytes,
                             std::string_view basename) {
#if CONFIG_CFB_SD_ENABLE
    if (!g_mounted) return false;
    ensure_subdir("waypoints");
    std::string full(WAYPOINTS_DIR);
    full.push_back('/');
    full.append(basename.empty() ? "library.cup" : std::string(basename));
    FILE* fp = std::fopen(full.c_str(), "wb");
    if (!fp) {
        ESP_LOGW(TAG, "fopen(%s) failed errno=%d", full.c_str(), errno);
        return false;
    }
    const std::size_t n = std::fwrite(bytes.data(), 1, bytes.size(), fp);
    std::fclose(fp);
    if (n != bytes.size()) {
        ESP_LOGW(TAG, "short write to %s (%zu/%zu)", full.c_str(), n, bytes.size());
        return false;
    }
    return true;
#else
    (void)bytes;
    return false;
#endif
}

bool read_pilots_file(const std::string& filename, std::string& out) {
#if CONFIG_CFB_SD_ENABLE
    if (!g_mounted) return false;
    std::string full(PILOTS_DIR);
    full.push_back('/');
    full.append(filename);
    FILE* fp = std::fopen(full.c_str(), "rb");
    if (!fp) return false;
    if (std::fseek(fp, 0, SEEK_END) != 0) { std::fclose(fp); return false; }
    const long sz = std::ftell(fp);
    if (sz < 0 || std::fseek(fp, 0, SEEK_SET) != 0) { std::fclose(fp); return false; }
    out.resize(static_cast<std::size_t>(sz));
    const std::size_t n = std::fread(out.data(), 1,
                                     static_cast<std::size_t>(sz), fp);
    std::fclose(fp);
    return n == static_cast<std::size_t>(sz);
#else
    (void)filename; (void)out;
    return false;
#endif
}

bool write_pilots_library(std::span<const std::uint8_t> bytes,
                          std::string_view basename) {
#if CONFIG_CFB_SD_ENABLE
    if (!g_mounted) return false;
    ensure_subdir("pilots");
    std::string full(PILOTS_DIR);
    full.push_back('/');
    full.append(basename.empty() ? "pilots.json" : std::string(basename));
    FILE* fp = std::fopen(full.c_str(), "wb");
    if (!fp) {
        ESP_LOGW(TAG, "fopen(%s) failed errno=%d", full.c_str(), errno);
        return false;
    }
    const std::size_t n = std::fwrite(bytes.data(), 1, bytes.size(), fp);
    std::fclose(fp);
    if (n != bytes.size()) {
        ESP_LOGW(TAG, "short write to %s (%zu/%zu)", full.c_str(), n, bytes.size());
        return false;
    }
    return true;
#else
    (void)bytes;
    return false;
#endif
}

bool read_tasks_file(const std::string& filename, std::string& out) {
#if CONFIG_CFB_SD_ENABLE
    if (!g_mounted) return false;
    std::string full(TASKS_DIR);
    full.push_back('/');
    full.append(filename);
    FILE* fp = std::fopen(full.c_str(), "rb");
    if (!fp) return false;
    if (std::fseek(fp, 0, SEEK_END) != 0) { std::fclose(fp); return false; }
    const long sz = std::ftell(fp);
    if (sz < 0 || std::fseek(fp, 0, SEEK_SET) != 0) { std::fclose(fp); return false; }
    out.resize(static_cast<std::size_t>(sz));
    const std::size_t n = std::fread(out.data(), 1,
                                     static_cast<std::size_t>(sz), fp);
    std::fclose(fp);
    return n == static_cast<std::size_t>(sz);
#else
    (void)filename; (void)out;
    return false;
#endif
}

bool write_tasks_library(std::span<const std::uint8_t> bytes,
                         std::string_view basename) {
#if CONFIG_CFB_SD_ENABLE
    if (!g_mounted) return false;
    ensure_subdir("tasks");
    std::string full(TASKS_DIR);
    full.push_back('/');
    full.append(basename.empty() ? "tasks.json" : std::string(basename));
    FILE* fp = std::fopen(full.c_str(), "wb");
    if (!fp) {
        ESP_LOGW(TAG, "fopen(%s) failed errno=%d", full.c_str(), errno);
        return false;
    }
    const std::size_t n = std::fwrite(bytes.data(), 1, bytes.size(), fp);
    std::fclose(fp);
    if (n != bytes.size()) {
        ESP_LOGW(TAG, "short write to %s (%zu/%zu)", full.c_str(), n, bytes.size());
        return false;
    }
    return true;
#else
    (void)bytes;
    return false;
#endif
}

bool archive_mirror_enabled() {
#if CONFIG_CFB_SD_ENABLE && CONFIG_CFB_SD_MIRROR_ARCHIVE
    return g_mounted;
#else
    return false;
#endif
}

bool format() {
#if CONFIG_CFB_SD_ENABLE
    // Drop any current mount so the format-time mount call gets a clean
    // slate. unmount_card() flushes FATFS and frees g_card.
    if (g_mounted) unmount_card();

#if CONFIG_CFB_SD_DRIVER_SPI
    if (!g_spi_init) {
        spi_bus_config_t bus_cfg = {};
        bus_cfg.mosi_io_num     = SD_MOSI_PIN;
        bus_cfg.miso_io_num     = SD_MISO_PIN;
        bus_cfg.sclk_io_num     = SD_CLK_PIN;
        bus_cfg.quadwp_io_num   = -1;
        bus_cfg.quadhd_io_num   = -1;
        bus_cfg.max_transfer_sz = 4096;
        const esp_err_t err = spi_bus_initialize(SPI2_HOST, &bus_cfg, SDSPI_DEFAULT_DMA);
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "spi_bus_initialize err=0x%x", err);
            g_fs_error = buf;
            ESP_LOGW(TAG, "format: %s", g_fs_error.c_str());
            return false;
        }
        g_spi_init = true;
    }

    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot         = SPI2_HOST;
    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.gpio_cs  = SD_CS_PIN;
    slot.host_id  = static_cast<spi_host_device_t>(host.slot);
#elif CONFIG_CFB_SD_DRIVER_SDMMC
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot         = SDMMC_HOST_SLOT_1;
    host.max_freq_khz = SDMMC_FREQ_HIGHSPEED;

    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.clk   = SD_CLK_PIN;
    slot.cmd   = SD_CMD_PIN;
    slot.d0    = SD_D0_PIN;
#if CONFIG_CFB_SD_BUS_WIDTH == 4
    slot.d1    = SD_D1_PIN;
    slot.d2    = SD_D2_PIN;
    slot.d3    = SD_D3_PIN;
    slot.width = 4;
#else
    slot.d3    = SD_D3_PIN;
    slot.width = 1;
#endif
    slot.cd    = SDMMC_SLOT_NO_CD;
    slot.flags = SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
#endif

    esp_vfs_fat_sdmmc_mount_config_t mount_cfg = {};
    mount_cfg.format_if_mount_failed = true;     // ← only differs from try_mount() here
    mount_cfg.max_files              = 4;
    mount_cfg.allocation_unit_size   = 16 * 1024;

    sdmmc_card_t* card  = nullptr;
#if CONFIG_CFB_SD_DRIVER_SPI
    const esp_err_t err = esp_vfs_fat_sdspi_mount(MOUNT_POINT, &host, &slot,
                                                  &mount_cfg, &card);
#elif CONFIG_CFB_SD_DRIVER_SDMMC
    const esp_err_t err = esp_vfs_fat_sdmmc_mount(MOUNT_POINT, &host, &slot,
                                                  &mount_cfg, &card);
#endif
    if (err != ESP_OK) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "format-mount err=0x%x", err);
        g_fs_error = buf;
        ESP_LOGW(TAG, "%s (card present?)", g_fs_error.c_str());
        return false;
    }

    g_card    = card;
    g_mounted = true;
    g_fs_error.clear();
    g_last_mount_err = ESP_OK;
    g_size = static_cast<std::uint64_t>(card->csd.capacity) * card->csd.sector_size;
    compute_free_space();

    if (mkdir(IGC_DIR, 0755) != 0 && errno != EEXIST) {
        ESP_LOGW(TAG, "mkdir(%s) errno=%d (non-fatal)", IGC_DIR, errno);
    }

    ESP_LOGI(TAG, "card formatted + mounted: %llu MB total, %llu MB free",
             g_size / (1024ULL * 1024),
             g_free / (1024ULL * 1024));
    return true;
#else
    return false;
#endif
}

}  // namespace sd_store
