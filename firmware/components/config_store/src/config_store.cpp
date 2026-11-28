#include "config_store/config_store.hpp"
#include "config_store/unit_password.hpp"

#include <array>
#include <cstdio>
#include <cstring>

#include <esp_log.h>
#include <esp_random.h>
#include <nvs.h>
#include <nvs_flash.h>

namespace config_store {

namespace {

constexpr char TAG[] = "config_store";
constexpr char NS[]  = "cfb_cfg";
constexpr char SCHEMA_VER_KEY[] = "schema_ver";
constexpr char NAV_TARGET_KEY[] = "nav_target";
constexpr char PORT_CFG_KEY[]   = "port_cfg";
constexpr char BAUD_FLARM_KEY[] = "baud_flarm";
constexpr char BAUD_INSTR_KEY[] = "baud_instr";
constexpr char INSTR_FILTER_KEY[] = "instr_filt";
constexpr char WIFI_SSID_KEY[]  = "wifi_ssid";
constexpr char WIFI_PASS_KEY[]  = "wifi_pass";
constexpr char TCP_PORT_FLARM_KEY[] = "tcp_port_f";
constexpr char TCP_PORT_LX_KEY[]    = "tcp_port_l";
constexpr char BLE_ENABLED_KEY[]    = "ble_enabled";
constexpr char BLE_INCLUDE_LX_KEY[] = "ble_inc_lx";
constexpr char RECENT_TASK_KEY[]    = "recent_task";
constexpr char SD_LAST_SHA_KEY[]    = "sd_last_sha";
constexpr char UART1_TRACE_KEY[]    = "uart1_trace";
constexpr char CHARGE_ENABLED_KEY[] = "chg_en";
constexpr char LED_MODE_KEY[]       = "led_mode";
// The unit's own WiFi password lives in its own namespace, so factory_reset()
// (which erases cfb_cfg) keeps it. Only a full flash erase makes a new one.
constexpr char ID_NS[]             = "cfb_id";
constexpr char UNIT_PASS_KEY[]     = "ap_pass";
// Every unit shared this password before v5. Kept only for units that were
// already using it, so an update does not lock their owner out.
constexpr char LEGACY_SHARED_PASS[] = "glider123";

// NVS string entries are bounded (~4 KB by default). One task with the
// per-task waypoint cap (32) and 64-char names fits in <2 KB. Keep this
// number generous but well under the bucket limit so a 2-line schema
// growth doesn't push us over.
constexpr std::size_t kRecentTaskMaxBytes = 3072;

// Stable on-flash layout for NavTarget. Keep fields aligned + padded to a
// fixed 32 bytes so a future code change can extend NavTarget without
// breaking NVS reads — we'll either version-tag or ignore unknown trailing
// bytes. `name` is stored as a bounded, null-terminated C string.
struct NavTargetBlob {
    double  lat_deg;
    double  lon_deg;
    uint8_t active;
    uint8_t _pad[3];
    char    name[12];
};
static_assert(sizeof(NavTargetBlob) == 32, "NavTargetBlob layout drift");

bool nvs_ready_ = false;
// NVS itself works (nvs_flash_init succeeded), even when the cfb_cfg migrations
// failed. Enough for unit_password(), which uses its own namespace.
bool nvs_flash_ok_ = false;

// Schema version — bump whenever a new NVS key is added or an existing one
// changes shape, and add a Migration entry below describing how to bring v(N)
// state forward to v(N+1). The current shipping layout is v1; v0 (pre-
// versioning) is treated as v1 because every key the bridge currently reads
// is byte-compatible with v1, and stamping the version on first boot avoids
// false-positive migration runs on pristine devices.
// v2 (2026-05-29) introduces the three-port `port_cfg` blob (V3β.1).
// migrate_v1_to_v2 seeds it from the legacy instr_filt + baud_instr keys.
// v3 (2026-10-29) adds `chg_en`, the USB-A charge-port user setting (V3.2
// rev d EN line). migrate_v2_to_v3 stores the default (on).
// v4 (2026-11-11) adds `led_mode`, the status/WiFi LED brightness (0 = on,
// 1 = dim, 2 = off). migrate_v3_to_v4 stores the default (on).
constexpr std::uint32_t kCurrentSchemaVersion = 5;

struct Migration {
    std::uint32_t from;
    std::uint32_t to;
    bool (*fn)(nvs_handle_t h);  // returns true on success; commit is handled by run_migrations()
};

// V1 default instrument filter (GpsOnly) when the legacy instr_filt key is
// absent — matches save_instr_filter()'s documented default in the header.
constexpr std::int32_t kDefaultInstrFilterV1 = 2;
// V1 default instrument baud (LX160-class vario at 4800 8N1).
constexpr std::int32_t kDefaultInstrBaudV1 = 4800;

// Seed the V3 three-port `port_cfg` blob from the legacy single-instrument
// keys. instr_filt + baud_instr are stored as i32 by save_instr_filter /
// save_baud_instr (see save_i32), so read them with nvs_get_i32. Missing
// keys fall back to the documented V1 defaults. Operates on the handle
// passed by run_migrations(); MUST NOT nvs_commit (run_migrations does).
bool migrate_v1_to_v2(nvs_handle_t h) {
    std::int32_t instr_filt = kDefaultInstrFilterV1;
    esp_err_t err = nvs_get_i32(h, INSTR_FILTER_KEY, &instr_filt);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGE(TAG, "migrate v1->v2: read %s err=%d", INSTR_FILTER_KEY, err);
        return false;
    }

    std::int32_t baud_instr = kDefaultInstrBaudV1;
    err = nvs_get_i32(h, BAUD_INSTR_KEY, &baud_instr);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGE(TAG, "migrate v1->v2: read %s err=%d", BAUD_INSTR_KEY, err);
        return false;
    }

    const port_config::PortArray ports = port_config::migrate_from_v1(
        static_cast<int>(instr_filt),
        static_cast<std::uint32_t>(baud_instr));

    std::uint8_t buf[port_config::kPortCfgBlobSize];
    const std::size_t n = port_config::serialize(ports, buf, sizeof(buf));
    if (n != port_config::kPortCfgBlobSize) {
        ESP_LOGE(TAG, "migrate v1->v2: serialize wrote %zu (expected %zu)",
                 n, port_config::kPortCfgBlobSize);
        return false;
    }

    err = nvs_set_blob(h, PORT_CFG_KEY, buf, port_config::kPortCfgBlobSize);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "migrate v1->v2: nvs_set_blob(%s) err=%d", PORT_CFG_KEY, err);
        return false;
    }
    ESP_LOGI(TAG, "migrate v1->v2: seeded port_cfg (instr_filt=%d baud_instr=%d)",
             static_cast<int>(instr_filt), static_cast<int>(baud_instr));
    return true;
}

// Seed `chg_en` = 1 (charge port on), the hardware default with R19 pulling
// EN high. Same handle / no-commit rules as migrate_v1_to_v2.
bool migrate_v2_to_v3(nvs_handle_t h) {
    const esp_err_t err = nvs_set_i32(h, CHARGE_ENABLED_KEY, 1);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "migrate v2->v3: nvs_set_i32(%s) err=%d", CHARGE_ENABLED_KEY, err);
        return false;
    }
    ESP_LOGI(TAG, "migrate v2->v3: seeded %s=1", CHARGE_ENABLED_KEY);
    return true;
}

// Seed `led_mode` = 0 (LEDs at full brightness, the behaviour before v4).
bool migrate_v3_to_v4(nvs_handle_t h) {
    const esp_err_t err = nvs_set_i32(h, LED_MODE_KEY, 0);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "migrate v3->v4: nvs_set_i32(%s) err=%d", LED_MODE_KEY, err);
        return false;
    }
    ESP_LOGI(TAG, "migrate v3->v4: seeded %s=0", LED_MODE_KEY);
    return true;
}

// Units updated from v4 that never had their WiFi password changed were on the
// shared default, glider123. Store it explicitly, so the update does not switch
// them to the new per-unit password behind the owner's back. A factory reset or
// the recovery button then moves them to the unit's own password. Units whose
// owner set a password keep it, as before.
bool migrate_v4_to_v5(nvs_handle_t h) {
    std::size_t len = 0;
    esp_err_t err = nvs_get_str(h, WIFI_PASS_KEY, nullptr, &len);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "migrate v4->v5: WiFi password already set, kept");
        return true;
    }
    if (err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGE(TAG, "migrate v4->v5: nvs_get_str(%s) err=%d", WIFI_PASS_KEY, err);
        return false;
    }
    err = nvs_set_str(h, WIFI_PASS_KEY, LEGACY_SHARED_PASS);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "migrate v4->v5: nvs_set_str(%s) err=%d", WIFI_PASS_KEY, err);
        return false;
    }
    ESP_LOGW(TAG, "migrate v4->v5: kept the old shared WiFi password; "
                  "the recovery button switches to the unit's own password");
    return true;
}

// Migrations run in order: each entry advances `from` -> `to`. To add one,
// bump kCurrentSchemaVersion and append `{N, N+1, migrate_vN_to_vNp1}`.
// The migrate fn may nvs_set_*/nvs_erase_key on the open handle but must
// NOT call nvs_commit() — run_migrations() commits once per step so a
// crash leaves the version stamp consistent with the data.
constexpr std::array<Migration, 4> kMigrations{{
    {1, 2, &migrate_v1_to_v2},
    {2, 3, &migrate_v2_to_v3},
    {3, 4, &migrate_v3_to_v4},
    {4, 5, &migrate_v4_to_v5},
}};

// Run pending migrations against the cfb_cfg namespace. On entry, NVS is
// already initialised (nvs_flash_init succeeded). Returns true when the
// namespace is at kCurrentSchemaVersion afterwards. Failure leaves the
// stored schema_ver unchanged so a re-run can retry.
bool run_migrations() {
    nvs_handle_t h = 0;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open(%s) for migration: err=%d", NS, err);
        return false;
    }

    std::uint32_t v = 0;
    err = nvs_get_u32(h, SCHEMA_VER_KEY, &v);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        // Pre-versioning device or fresh NVS. Either way the on-flash layout
        // is what current code reads, so stamp v1 and continue.
        v = kCurrentSchemaVersion;
        err = nvs_set_u32(h, SCHEMA_VER_KEY, v);
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "schema_ver initial stamp err=%d", err);
            return false;
        }
        ESP_LOGI(TAG, "schema_ver: stamped initial v%u", v);
        return true;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_get_u32(schema_ver) err=%d", err);
        nvs_close(h);
        return false;
    }

    if (v == kCurrentSchemaVersion) {
        ESP_LOGI(TAG, "schema_ver: at v%u (current)", v);
        nvs_close(h);
        return true;
    }

    if (v > kCurrentSchemaVersion) {
        // NVS was written by a newer firmware; the current build doesn't know
        // how to read its layout safely. Fail closed so we don't clobber
        // future fields by half-updating them.
        ESP_LOGE(TAG, "schema_ver v%u > current v%u — downgrade not supported",
                 v, kCurrentSchemaVersion);
        nvs_close(h);
        return false;
    }

    // v < kCurrentSchemaVersion: walk migrations until we reach current.
    while (v < kCurrentSchemaVersion) {
        bool stepped = false;
        for (const auto& m : kMigrations) {
            if (m.from != v) continue;
            ESP_LOGI(TAG, "schema_ver: migrating v%u -> v%u", m.from, m.to);
            if (!m.fn(h)) {
                ESP_LOGE(TAG, "migration v%u -> v%u failed", m.from, m.to);
                nvs_close(h);
                return false;
            }
            err = nvs_set_u32(h, SCHEMA_VER_KEY, m.to);
            if (err == ESP_OK) err = nvs_commit(h);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "schema_ver write after v%u->v%u err=%d",
                         m.from, m.to, err);
                nvs_close(h);
                return false;
            }
            v = m.to;
            stepped = true;
            break;
        }
        if (!stepped) {
            ESP_LOGE(TAG, "no migration registered for v%u -> v%u",
                     v, kCurrentSchemaVersion);
            nvs_close(h);
            return false;
        }
    }
    nvs_close(h);
    ESP_LOGI(TAG, "schema_ver: migrated to v%u", v);
    return true;
}

}  // namespace

void init() {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS needs erase (%d) — erasing + retrying", err);
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_flash_init failed: %d — persistence disabled", err);
        return;
    }
    nvs_flash_ok_ = true;

    if (!run_migrations()) {
        ESP_LOGE(TAG, "schema migration failed — persistence disabled");
        return;
    }

    nvs_ready_ = true;
    ESP_LOGI(TAG, "NVS ready (schema v%u)", kCurrentSchemaVersion);
}

bool apply_pending(const PendingConfig& p) {
    if (!nvs_ready_) return false;

    nvs_handle_t h = 0;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "apply_pending nvs_open err=%d", err);
        return false;
    }

    auto set_str_field = [&](const char* key,
                             const std::optional<std::string>& v) -> esp_err_t {
        if (!v) return ESP_OK;
        return nvs_set_str(h, key, v->c_str());
    };
    auto set_i32_field = [&](const char* key,
                             const std::optional<int>& v) -> esp_err_t {
        if (!v) return ESP_OK;
        return nvs_set_i32(h, key, static_cast<std::int32_t>(*v));
    };

    err = set_str_field(WIFI_SSID_KEY,      p.wifi_ssid);
    if (err == ESP_OK) err = set_str_field(WIFI_PASS_KEY,      p.wifi_pass);
    if (err == ESP_OK) err = set_i32_field(TCP_PORT_FLARM_KEY, p.tcp_port_flarm);
    if (err == ESP_OK) err = set_i32_field(TCP_PORT_LX_KEY,    p.tcp_port_lx);
    if (err == ESP_OK) err = set_i32_field(BAUD_FLARM_KEY,     p.baud_flarm);
    if (err == ESP_OK) err = set_i32_field(BAUD_INSTR_KEY,     p.baud_instr);
    auto set_bool_field = [&](const char* key,
                              const std::optional<bool>& v) -> esp_err_t {
        if (!v) return ESP_OK;
        return nvs_set_i32(h, key, *v ? 1 : 0);
    };
    if (err == ESP_OK) err = set_bool_field(CHARGE_ENABLED_KEY, p.charge_enabled);
    if (err == ESP_OK) err = set_bool_field(BLE_ENABLED_KEY,    p.ble_enabled);
    if (err == ESP_OK) err = set_bool_field(BLE_INCLUDE_LX_KEY, p.ble_include_lx);
    if (err == ESP_OK) err = set_i32_field(LED_MODE_KEY,       p.led_mode);

    if (err == ESP_OK && p.ports) {
        std::uint8_t buf[port_config::kPortCfgBlobSize];
        const std::size_t n = port_config::serialize(*p.ports, buf, sizeof(buf));
        if (n != port_config::kPortCfgBlobSize) {
            ESP_LOGW(TAG, "apply_pending port_cfg serialize wrote %zu (expected %zu)",
                     n, port_config::kPortCfgBlobSize);
            err = ESP_FAIL;
        } else {
            err = nvs_set_blob(h, PORT_CFG_KEY, buf, port_config::kPortCfgBlobSize);
        }
    }

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "apply_pending nvs_set err=%d (uncommitted writes discarded)", err);
        nvs_close(h);
        return false;
    }

    err = nvs_commit(h);
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "apply_pending commit err=%d", err);
        return false;
    }
    return true;
}

bool load_nav_target() {
    if (!nvs_ready_) return false;

    nvs_handle_t h = 0;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;

    NavTargetBlob b{};
    size_t sz = sizeof(b);
    const esp_err_t err = nvs_get_blob(h, NAV_TARGET_KEY, &b, &sz);
    nvs_close(h);
    if (err != ESP_OK || sz != sizeof(b)) {
        if (err != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGW(TAG, "nvs_get_blob(%s): err=%d sz=%u",
                     NAV_TARGET_KEY, err, static_cast<unsigned>(sz));
        }
        return false;
    }

    // Defensive: ensure name is null-terminated even if someone nvs_set_blob'd
    // a garbage name[] field by hand.
    b.name[sizeof(b.name) - 1] = '\0';

    telemetry::NavTarget t;
    t.name    = b.name;
    t.lat_deg = b.lat_deg;
    t.lon_deg = b.lon_deg;
    t.active  = b.active != 0;
    telemetry::set_target(t);

    ESP_LOGI(TAG, "loaded nav target: name='%s' active=%d lat=%.6f lon=%.6f",
             t.name.c_str(), t.active ? 1 : 0, t.lat_deg, t.lon_deg);
    return true;
}

bool save_nav_target(const telemetry::NavTarget& t) {
    if (!nvs_ready_) return false;

    nvs_handle_t h = 0;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;

    NavTargetBlob b{};
    // snprintf truncates safely at name[11] so byte 11 stays '\0'.
    std::snprintf(b.name, sizeof(b.name), "%s", t.name.c_str());
    b.lat_deg = t.lat_deg;
    b.lon_deg = t.lon_deg;
    b.active  = t.active ? 1 : 0;

    esp_err_t err = nvs_set_blob(h, NAV_TARGET_KEY, &b, sizeof(b));
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "save_nav_target nvs err=%d", err);
        return false;
    }
    return true;
}

bool load_port_cfg(port_config::PortArray& out) {
    if (!nvs_ready_) return false;

    nvs_handle_t h = 0;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;

    std::uint8_t buf[port_config::kPortCfgBlobSize];
    size_t sz = sizeof(buf);
    const esp_err_t err = nvs_get_blob(h, PORT_CFG_KEY, buf, &sz);
    nvs_close(h);
    if (err != ESP_OK) {
        if (err != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGW(TAG, "nvs_get_blob(%s): err=%d sz=%u",
                     PORT_CFG_KEY, err, static_cast<unsigned>(sz));
        }
        return false;
    }

    port_config::PortArray parsed{};
    if (!port_config::deserialize(buf, sz, parsed)) {
        ESP_LOGW(TAG, "port_cfg deserialize failed (sz=%u) — keeping defaults",
                 static_cast<unsigned>(sz));
        return false;
    }
    out = parsed;
    return true;
}

bool save_port_cfg(const port_config::PortArray& p) {
    if (!nvs_ready_) return false;

    std::uint8_t buf[port_config::kPortCfgBlobSize];
    const std::size_t n = port_config::serialize(p, buf, sizeof(buf));
    if (n != port_config::kPortCfgBlobSize) {
        ESP_LOGW(TAG, "save_port_cfg serialize wrote %zu (expected %zu)",
                 n, port_config::kPortCfgBlobSize);
        return false;
    }

    nvs_handle_t h = 0;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;

    esp_err_t err = nvs_set_blob(h, PORT_CFG_KEY, buf, port_config::kPortCfgBlobSize);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "save_port_cfg nvs err=%d", err);
        return false;
    }
    return true;
}

namespace {

bool load_i32(const char* key, int& out) {
    if (!nvs_ready_) return false;
    nvs_handle_t h = 0;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;
    std::int32_t v = 0;
    const esp_err_t err = nvs_get_i32(h, key, &v);
    nvs_close(h);
    if (err != ESP_OK) {
        if (err != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGW(TAG, "nvs_get_i32(%s): err=%d", key, err);
        }
        return false;
    }
    out = static_cast<int>(v);
    return true;
}

bool save_i32(const char* key, int val) {
    if (!nvs_ready_) return false;
    nvs_handle_t h = 0;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t err = nvs_set_i32(h, key, static_cast<std::int32_t>(val));
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "save_i32(%s) nvs err=%d", key, err);
        return false;
    }
    return true;
}

}  // namespace

bool load_baud_flarm(int& baud) { return load_i32(BAUD_FLARM_KEY, baud); }
bool save_baud_flarm(int baud)  { return save_i32(BAUD_FLARM_KEY, baud); }
bool load_baud_instr(int& baud) { return load_i32(BAUD_INSTR_KEY, baud); }
bool save_baud_instr(int baud)  { return save_i32(BAUD_INSTR_KEY, baud); }
bool load_instr_filter(int& filter) { return load_i32(INSTR_FILTER_KEY, filter); }
bool save_instr_filter(int filter)  { return save_i32(INSTR_FILTER_KEY, filter); }
bool load_tcp_port_flarm(int& port) { return load_i32(TCP_PORT_FLARM_KEY, port); }
bool save_tcp_port_flarm(int port)  { return save_i32(TCP_PORT_FLARM_KEY, port); }
bool load_tcp_port_lx(int& port)    { return load_i32(TCP_PORT_LX_KEY, port); }
bool save_tcp_port_lx(int port)     { return save_i32(TCP_PORT_LX_KEY, port); }

bool load_ble_enabled(bool& enabled) {
    int v = 0;
    if (!load_i32(BLE_ENABLED_KEY, v)) return false;
    enabled = (v != 0);
    return true;
}
bool save_ble_enabled(bool enabled) {
    return save_i32(BLE_ENABLED_KEY, enabled ? 1 : 0);
}
bool load_ble_include_lx(bool& include) {
    int v = 0;
    if (!load_i32(BLE_INCLUDE_LX_KEY, v)) return false;
    include = (v != 0);
    return true;
}
bool save_ble_include_lx(bool include) {
    return save_i32(BLE_INCLUDE_LX_KEY, include ? 1 : 0);
}
bool load_uart1_trace(bool& enabled) {
    int v = 0;
    if (!load_i32(UART1_TRACE_KEY, v)) return false;
    enabled = (v != 0);
    return true;
}
bool save_uart1_trace(bool enabled) {
    return save_i32(UART1_TRACE_KEY, enabled ? 1 : 0);
}
bool load_charge_enabled(bool& enabled) {
    int v = 0;
    if (!load_i32(CHARGE_ENABLED_KEY, v)) return false;
    enabled = (v != 0);
    return true;
}
bool load_led_mode(int& mode) {
    int v = 0;
    if (!load_i32(LED_MODE_KEY, v) || v < 0 || v > 2) return false;
    mode = v;
    return true;
}

namespace {

bool load_str(const char* key, std::string& out, std::size_t cap) {
    if (!nvs_ready_) return false;
    nvs_handle_t h = 0;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;
    size_t sz = 0;
    esp_err_t err = nvs_get_str(h, key, nullptr, &sz);
    if (err != ESP_OK || sz == 0 || sz > cap) {
        nvs_close(h);
        if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGW(TAG, "nvs_get_str(%s) size probe err=%d", key, err);
        }
        return false;
    }
    std::string buf;
    buf.resize(sz);  // includes trailing NUL
    err = nvs_get_str(h, key, buf.data(), &sz);
    nvs_close(h);
    if (err != ESP_OK) return false;
    if (!buf.empty() && buf.back() == '\0') buf.pop_back();
    out = std::move(buf);
    return true;
}

bool save_str(const char* key, const std::string& val) {
    if (!nvs_ready_) return false;
    nvs_handle_t h = 0;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t err = nvs_set_str(h, key, val.c_str());
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "save_str(%s) err=%d", key, err);
        return false;
    }
    return true;
}

}  // namespace

bool load_wifi_ssid(std::string& ssid) { return load_str(WIFI_SSID_KEY, ssid, 33); }
bool save_wifi_ssid(const std::string& ssid) { return save_str(WIFI_SSID_KEY, ssid); }
bool load_wifi_pass(std::string& pass) { return load_str(WIFI_PASS_KEY, pass, 65); }
bool save_wifi_pass(const std::string& pass) { return save_str(WIFI_PASS_KEY, pass); }

bool save_last_sd_attempt_sha256(const std::array<std::uint8_t, 32>& sha) {
    if (!nvs_ready_) return false;
    nvs_handle_t h = 0;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t err = nvs_set_blob(h, SD_LAST_SHA_KEY, sha.data(), sha.size());
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "save_last_sd_attempt_sha256 err=%d", err);
        return false;
    }
    return true;
}

bool load_last_sd_attempt_sha256(std::array<std::uint8_t, 32>& out) {
    if (!nvs_ready_) return false;
    nvs_handle_t h = 0;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;
    size_t sz = out.size();
    const esp_err_t err = nvs_get_blob(h, SD_LAST_SHA_KEY, out.data(), &sz);
    nvs_close(h);
    if (err != ESP_OK || sz != out.size()) {
        if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
            ESP_LOGW(TAG, "load_last_sd_attempt_sha256 err=%d", err);
        }
        return false;
    }
    return true;
}

bool clear_last_sd_attempt_sha256() {
    if (!nvs_ready_) return false;
    nvs_handle_t h = 0;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t err = nvs_erase_key(h, SD_LAST_SHA_KEY);
    if (err == ESP_OK || err == ESP_ERR_NVS_NOT_FOUND) err = nvs_commit(h);
    nvs_close(h);
    return err == ESP_OK || err == ESP_ERR_NVS_NOT_FOUND;
}

bool save_recent_task(const telemetry::Task& task) {
    const std::string json = telemetry::serialize_task_object(task);
    if (json.size() > kRecentTaskMaxBytes) {
        ESP_LOGW(TAG, "recent_task too large (%zu > %zu) — not saving",
                 json.size(), kRecentTaskMaxBytes);
        return false;
    }
    return save_str(RECENT_TASK_KEY, json);
}

bool load_recent_task(telemetry::Task& out) {
    std::string buf;
    if (!load_str(RECENT_TASK_KEY, buf, kRecentTaskMaxBytes)) return false;
    if (!telemetry::parse_task_object(buf, out)) {
        ESP_LOGW(TAG, "recent_task parse failed — discarding stored entry");
        return false;
    }
    return true;
}

bool clear_recent_task() {
    if (!nvs_ready_) return false;
    nvs_handle_t h = 0;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t err = nvs_erase_key(h, RECENT_TASK_KEY);
    if (err == ESP_OK || err == ESP_ERR_NVS_NOT_FOUND) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(TAG, "clear_recent_task err=%d", err);
        return false;
    }
    return true;
}

bool factory_reset() {
    // Erase the whole namespace. ESP-IDF has `nvs_erase_all` (requires
    // READWRITE handle) which wipes only our keys, leaving other namespaces
    // (e.g. WiFi calibration, BT bonding) intact.
    if (!nvs_ready_) return false;
    nvs_handle_t h = 0;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t err = nvs_erase_all(h);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "factory_reset err=%d", err);
        return false;
    }
    ESP_LOGW(TAG, "factory reset — config namespace cleared");
    return true;
}

bool clear_wifi_credentials() {
    if (!nvs_ready_) return false;
    nvs_handle_t h = 0;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return false;
    esp_err_t err = ESP_OK;
    for (const char* key : {WIFI_SSID_KEY, WIFI_PASS_KEY}) {
        const esp_err_t e = nvs_erase_key(h, key);
        if (e != ESP_OK && e != ESP_ERR_NVS_NOT_FOUND) err = e;
    }
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "clear_wifi_credentials err=%d", err);
        return false;
    }
    ESP_LOGW(TAG, "WiFi credentials cleared — AP falls back to the default SSID/password");
    return true;
}

bool unit_password(std::string& out) {
    static std::string cached;
    if (!cached.empty()) {
        out = cached;
        return true;
    }
    // Not nvs_ready_: a failed cfb_cfg migration (or NVS from a newer firmware)
    // must not send the unit back to a shared default password.
    if (!nvs_flash_ok_) return false;
    nvs_handle_t h = 0;
    if (nvs_open(ID_NS, NVS_READWRITE, &h) != ESP_OK) return false;
    char buf[32] = {};
    std::size_t len = sizeof(buf);
    esp_err_t err = nvs_get_str(h, UNIT_PASS_KEY, buf, &len);
    if (err == ESP_OK && is_unit_password(buf)) {
        cached = buf;
    } else {
        // First boot (or a full flash erase): make one. esp_fill_random is the
        // hardware RNG; it is a true random source once the radio runs, and the
        // bootloader seeds it from SAR ADC noise before that.
        std::string pass;
        while (pass.empty()) {
            std::uint8_t random[kUnitPasswordRandomBytes];
            esp_fill_random(random, sizeof(random));
            pass = format_unit_password(random, sizeof(random));
        }
        err = nvs_set_str(h, UNIT_PASS_KEY, pass.c_str());
        if (err == ESP_OK) err = nvs_commit(h);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "unit_password: store err=%d", err);
            nvs_close(h);
            return false;
        }
        ESP_LOGW(TAG, "unit_password: made a new WiFi password for this unit");
        cached = pass;
    }
    nvs_close(h);
    out = cached;
    return true;
}

}  // namespace config_store
