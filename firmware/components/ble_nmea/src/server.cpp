#include "ble_nmea/server.hpp"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

#include <nimble/nimble_port.h>
#include <nimble/nimble_port_freertos.h>
#include <host/ble_hs.h>
#include <host/ble_uuid.h>
#include <host/util/util.h>
#include <services/gap/ble_svc_gap.h>
#include <services/gatt/ble_svc_gatt.h>

namespace ble_nmea {

namespace {

constexpr char TAG[] = "ble_nmea";

// HM-10 BLE-serial service + characteristic, 16-bit short form. Per NimBLE
// convention we declare 16-bit UUIDs; the on-air layout expands to
// 0000XXXX-0000-1000-8000-00805F9B34FB which is exactly what the PowerFLARM
// BT link advertises.
constexpr std::uint16_t SVC_UUID  = 0xFFE0;
constexpr std::uint16_t CHAR_UUID = 0xFFE1;

// Default BLE MTU minus ATT header. Clients that negotiate larger MTU will
// work too; we stay conservative to match the PowerFLARM's 20-byte chunks.
constexpr std::size_t NOTIFY_CHUNK_MAX = 20;

// Runtime state. Only one connection is tracked for notify routing; a second
// connection (we allow up to 2) will still be accepted but notifies go to
// the most recently subscribed client — fine for the viewer use case.
std::atomic<std::uint16_t> g_conn_handle{BLE_HS_CONN_HANDLE_NONE};
std::atomic<std::uint16_t> g_char_val_handle{0};
std::atomic<bool>          g_notify_enabled{false};
std::atomic<unsigned long> g_notifies_sent{0};
std::atomic<unsigned long> g_drops{0};
std::atomic<LinkCallback>  g_link_cb{nullptr};
Config                     g_cfg{};
char                       g_addr_str[18] = {0};  // "aa:bb:cc:dd:ee:ff\0"

// Producer→TX decoupling. push_nmea_line() drops a fixed-size copy onto a
// bounded queue; a dedicated tx task pulls from it and calls the (blocking)
// ble_gatts_notify_custom(). Decouples BLE controller back-pressure from the
// FLARM/LX RX tasks that also feed TCP and WebSocket — a slow BLE link no
// longer stalls those producers. Bench 2026-04-26 caught the original symptom:
// XCSoar's TCP keepalive dropped because the shared RX task was stuck in a
// notify_custom call. Drops on overflow are intentional; counted via g_drops.
constexpr std::size_t MAX_LINE_LEN = 200;
constexpr std::size_t QUEUE_DEPTH  = 32;

struct LineBuf {
    std::uint16_t len;
    char          data[MAX_LINE_LEN];
};

QueueHandle_t g_tx_queue = nullptr;

// Per-connection inbound-line accumulator. One active connection at a time
// (we route notifies to the most-recently-subscribed handle) and at most two
// connections accepted, so a single accumulator is sufficient. Guarded by
// the NimBLE host task's serialization — all char_access_cb invocations come
// from that task.
constexpr std::size_t INBOUND_LINE_MAX = 160;
std::string g_inbound_acc;

// NimBLE's BLE_UUID16_DECLARE macro uses a compound literal with address-of,
// which is valid C but not C++. Declare persistent UUID objects instead.
const ble_uuid16_t k_svc_uuid  = BLE_UUID16_INIT(SVC_UUID);
const ble_uuid16_t k_char_uuid = BLE_UUID16_INIT(CHAR_UUID);

// Forward decls for NimBLE callbacks.
int  gap_event_cb(struct ble_gap_event* event, void* arg);
int  char_access_cb(std::uint16_t conn_handle, std::uint16_t attr_handle,
                    struct ble_gatt_access_ctxt* ctxt, void* arg);
void advertise();
void tx_task(void* arg);

// GATT service table. NimBLE writes the runtime attr handle into
// `s_char_val_handle_storage` (its API expects `uint16_t*`) in
// ble_gatts_start(), which the host runs just before sync_cb. It is still 0
// when ble_gatts_add_svcs() returns: that call only queues the table. So
// on_sync() mirrors the value into `g_char_val_handle` (atomic, declared
// above), and all cross-task readers consult the atomic. Mirroring any earlier
// leaves it 0, and then no subscribe ever matches and no notify is ever sent.
std::uint16_t s_char_val_handle_storage = 0;

const struct ble_gatt_chr_def s_chars[] = {
    {
        .uuid      = reinterpret_cast<const ble_uuid_t*>(&k_char_uuid),
        .access_cb = char_access_cb,
        .arg       = nullptr,
        .descriptors = nullptr,
        .flags     = static_cast<ble_gatt_chr_flags>(
                       BLE_GATT_CHR_F_READ
                     | BLE_GATT_CHR_F_WRITE
                     | BLE_GATT_CHR_F_WRITE_NO_RSP
                     | BLE_GATT_CHR_F_NOTIFY),
        .min_key_size = 0,
        .val_handle   = &s_char_val_handle_storage,
        .cpfd         = nullptr,
    },
    { /* terminator */ }
};

const struct ble_gatt_svc_def s_services[] = {
    {
        .type            = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid            = reinterpret_cast<const ble_uuid_t*>(&k_svc_uuid),
        .includes        = nullptr,
        .characteristics = s_chars,
    },
    { /* terminator */ }
};

int char_access_cb(std::uint16_t conn_handle, std::uint16_t /*attr_handle*/,
                   struct ble_gatt_access_ctxt* ctxt, void* /*arg*/) {
    switch (ctxt->op) {
        case BLE_GATT_ACCESS_OP_READ_CHR: {
            // Some clients do an initial read of the characteristic before
            // subscribing. Respond with an empty string — the real channel
            // is notify.
            static const char kEmpty[] = "";
            os_mbuf_append(ctxt->om, kEmpty, 0);
            return 0;
        }
        case BLE_GATT_ACCESS_OP_WRITE_CHR: {
            // Inbound bytes from the phone — log them so we can see what
            // SeeYou Navigator / other apps actually send. This is the data
            // we'd eventually pipe into router::send_and_wait_pflac() or
            // forward to UART2 (LX160) for RMB navigation relay.
            std::uint16_t total = OS_MBUF_PKTLEN(ctxt->om);
            char buf[256];
            std::uint16_t copied = 0;
            int rc = ble_hs_mbuf_to_flat(ctxt->om, buf, sizeof(buf) - 1, &copied);
            if (rc != 0) {
                ESP_LOGW(TAG, "write conn=%u: mbuf_to_flat rc=%d (len=%u)",
                         conn_handle, rc, total);
                return 0;
            }
            buf[copied] = '\0';
            // Assemble `\r\n`-terminated lines across successive writes.
            // LK8000 / similar can split a single $GPRMB across two 20-byte
            // BLE notifies, so we accumulate until a terminator arrives.
            for (std::uint16_t i = 0; i < copied; ++i) {
                const char c = buf[i];
                if (c == '\n' || c == '\r') {
                    if (!g_inbound_acc.empty() && g_inbound_acc.front() == '$'
                            && g_cfg.inbound_line_cb) {
                        g_cfg.inbound_line_cb(std::string_view(g_inbound_acc));
                    }
                    g_inbound_acc.clear();
                } else {
                    if (g_inbound_acc.size() < INBOUND_LINE_MAX) {
                        g_inbound_acc.push_back(c);
                    } else {
                        // Runaway — drop accumulated bytes to resync on the
                        // next line terminator.
                        g_inbound_acc.clear();
                    }
                }
            }
            ESP_LOGD(TAG, "  <-- write conn=%u len=%u (acc=%zu)",
                     conn_handle, copied, g_inbound_acc.size());
            return 0;
        }
        default:
            return BLE_ATT_ERR_UNLIKELY;
    }
}

void print_addr(const std::uint8_t* addr) {
    ESP_LOGI(TAG, "  addr=%02x:%02x:%02x:%02x:%02x:%02x",
             addr[5], addr[4], addr[3], addr[2], addr[1], addr[0]);
}

int gap_event_cb(struct ble_gap_event* event, void* /*arg*/) {
    switch (event->type) {
        case BLE_GAP_EVENT_CONNECT:
            if (event->connect.status == 0) {
                ESP_LOGI(TAG, "connected conn=%u", event->connect.conn_handle);
                g_conn_handle.store(event->connect.conn_handle);
                if (const auto cb = g_link_cb.load()) cb(true, 0);
            } else {
                ESP_LOGW(TAG, "connect failed status=%d", event->connect.status);
                advertise();
            }
            return 0;
        case BLE_GAP_EVENT_DISCONNECT:
            ESP_LOGI(TAG, "disconnected reason=0x%02x",
                     event->disconnect.reason);
            g_conn_handle.store(BLE_HS_CONN_HANDLE_NONE);
            g_notify_enabled.store(false);
            if (const auto cb = g_link_cb.load()) cb(false, event->disconnect.reason);
            // Clear the inbound-line accumulator so a stale partial sentence
            // from this client can't bleed into the next one's first $GPRMB.
            g_inbound_acc.clear();
            advertise();
            return 0;
        case BLE_GAP_EVENT_SUBSCRIBE:
            ESP_LOGI(TAG, "subscribe conn=%u attr=%u notify=%d indicate=%d",
                     event->subscribe.conn_handle, event->subscribe.attr_handle,
                     event->subscribe.cur_notify, event->subscribe.cur_indicate);
            if (event->subscribe.attr_handle ==
                    g_char_val_handle.load(std::memory_order_acquire)) {
                g_notify_enabled.store(event->subscribe.cur_notify != 0);
            }
            return 0;
        case BLE_GAP_EVENT_MTU:
            ESP_LOGI(TAG, "mtu conn=%u mtu=%u",
                     event->mtu.conn_handle, event->mtu.value);
            return 0;
        case BLE_GAP_EVENT_ADV_COMPLETE:
            advertise();
            return 0;
        default:
            return 0;
    }
}

void advertise() {
    struct ble_gap_adv_params adv_params = {};
    adv_params.conn_mode = BLE_GAP_CONN_MODE_UND;
    adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    // Advertise at 100-200 ms (0xA0=160 * 0.625ms, 0x140=320 * 0.625ms).
    // Originally 20-40 ms (fast-connect) but that kept the BLE radio on-air
    // ~25-50x/sec, which on the ESP32-S3's shared-antenna SW-coex setup
    // (CONFIG_ESP_COEX_SW_COEXIST_ENABLE=y) deferred enough WiFi packets that
    // XCSoar TCP connections to :2000/:4000 saw SYN-ACK timeouts during the
    // bench test 2026-04-26. 100-200 ms is what production BLE-FLARM
    // peripherals (e.g. PowerFLARM BT link) use anyway; phone discovery still
    // works, just adds ~100 ms to a cold scan.
    adv_params.itvl_min = 0xA0;
    adv_params.itvl_max = 0x140;

    struct ble_hs_adv_fields fields = {};
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.tx_pwr_lvl_is_present = 1;
    fields.tx_pwr_lvl = BLE_HS_ADV_TX_PWR_LVL_AUTO;
    fields.name = reinterpret_cast<const std::uint8_t*>(g_cfg.device_name);
    fields.name_len = static_cast<std::uint8_t>(std::strlen(g_cfg.device_name));
    fields.name_is_complete = 1;

    // Advertise the 16-bit service UUID so apps that filter by service pick
    // us up without needing to read the GATT tree first.
    fields.uuids16 = const_cast<ble_uuid16_t*>(&k_svc_uuid);
    fields.num_uuids16 = 1;
    fields.uuids16_is_complete = 1;

    int rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        ESP_LOGW(TAG, "adv_set_fields rc=%d", rc);
        return;
    }
    rc = ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, nullptr, BLE_HS_FOREVER,
                           &adv_params, gap_event_cb, nullptr);
    if (rc != 0) {
        ESP_LOGW(TAG, "adv_start rc=%d", rc);
    } else {
        ESP_LOGI(TAG, "advertising as '%s' svc=0x%04x", g_cfg.device_name, SVC_UUID);
    }
}

void on_sync() {
    g_char_val_handle.store(s_char_val_handle_storage, std::memory_order_release);
    ESP_LOGI(TAG, "characteristic value handle=%u", s_char_val_handle_storage);

    // Ensure we have a public address; fall back to random if not.
    std::uint8_t addr_type = 0;
    int rc = ble_hs_util_ensure_addr(0);
    configASSERT(rc == 0);
    rc = ble_hs_id_infer_auto(0, &addr_type);
    if (rc != 0) {
        ESP_LOGW(TAG, "infer_auto rc=%d", rc);
    } else {
        std::uint8_t addr[6];
        ble_hs_id_copy_addr(addr_type, addr, nullptr);
        std::snprintf(g_addr_str, sizeof(g_addr_str),
                      "%02x:%02x:%02x:%02x:%02x:%02x",
                      addr[5], addr[4], addr[3], addr[2], addr[1], addr[0]);
        ESP_LOGI(TAG, "host synced; addr_type=%d", addr_type);
        print_addr(addr);
    }
    advertise();
}

void on_reset(int reason) {
    ESP_LOGW(TAG, "host reset reason=%d", reason);
}

void host_task(void* /*arg*/) {
    ESP_LOGI(TAG, "NimBLE host task started");
    nimble_port_run();                 // returns only on nimble_port_stop()
    nimble_port_freertos_deinit();
}

void mock_nmea_task(void* /*arg*/) {
    // Minimal synthetic stream: a GPS-fixed location drifting slowly over time,
    // plus a quiet PFLAU. Enough to get SeeYou Navigator to show a fix on
    // the map and exercise the BLE notify path without a real FLARM wired.
    // Coordinates: the portal's demo position in the French Alps.
    const double base_lat = 44.7051;
    const double base_lon =  6.6163;
    int    tick = 0;
    char   line[128];
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(1000 / (g_cfg.mock_hz > 0 ? g_cfg.mock_hz : 1)));

        // Always tap the lines into telemetry when a tap is registered, even
        // when no BLE client is connected — that way /api/status and the nav
        // emitter reflect the mock GPS fix regardless of phone state.

        const double dlat = (static_cast<double>(tick % 60) - 30.0) * 0.00005;
        const double dlon = 0.0;
        const double lat = base_lat + dlat;
        const double lon = base_lon + dlon;
        const int    lat_deg = static_cast<int>(lat);
        const double lat_min = (lat - lat_deg) * 60.0;
        const int    lon_deg = static_cast<int>(lon);
        const double lon_min = (lon - lon_deg) * 60.0;
        const int    hh = (tick / 3600) % 24;
        const int    mm = (tick / 60)   % 60;
        const int    ss =  tick         % 60;

        auto emit = [&](const char* l) {
            if (g_cfg.mock_tap) g_cfg.mock_tap(l);
            if (g_conn_handle.load() != BLE_HS_CONN_HANDLE_NONE &&
                g_notify_enabled.load()) {
                push_nmea_line(l);
            }
        };

        // $GPGGA
        std::snprintf(line, sizeof(line),
            "$GPGGA,%02d%02d%02d.00,%02d%07.4f,N,%03d%07.4f,E,1,08,0.9,250.0,M,47.0,M,,",
            hh, mm, ss, lat_deg, lat_min, lon_deg, lon_min);
        emit(line);
        // $GPRMC
        std::snprintf(line, sizeof(line),
            "$GPRMC,%02d%02d%02d.00,A,%02d%07.4f,N,%03d%07.4f,E,45.0,90.0,230426,,,A",
            hh, mm, ss, lat_deg, lat_min, lon_deg, lon_min);
        emit(line);
        // $PFLAU — no traffic, gps locked, tx on
        emit("$PFLAU,0,1,1,1,0,,0,,,");
        ++tick;
    }
}

std::uint8_t nmea_checksum(std::string_view body) {
    std::uint8_t cs = 0;
    for (char c : body) cs = static_cast<std::uint8_t>(cs ^ static_cast<std::uint8_t>(c));
    return cs;
}

void tx_task(void* /*arg*/) {
    LineBuf lb{};
    while (true) {
        if (xQueueReceive(g_tx_queue, &lb, portMAX_DELAY) != pdTRUE) continue;

        // Drain quietly while no client is subscribed — keeps the queue from
        // wedging if a producer pushed under a brief race with disconnect.
        if (g_conn_handle.load() == BLE_HS_CONN_HANDLE_NONE) continue;
        if (!g_notify_enabled.load()) continue;
        const std::uint16_t val_handle =
            g_char_val_handle.load(std::memory_order_acquire);
        if (val_handle == 0) continue;

        std::string_view line(lb.data, lb.len);

        // Build the on-wire shape: leading '$' (kept as-is), checksum from
        // '$'+1 to end, then *XX\r\n. Caller may have included *XX already.
        char framed[256];
        std::size_t n = 0;
        if (line.size() >= 3 && line[line.size() - 3] == '*') {
            n = line.size();
            if (n + 2 > sizeof(framed)) continue;
            std::memcpy(framed, line.data(), n);
            framed[n++] = '\r';
            framed[n++] = '\n';
        } else {
            if (line.empty() || line[0] != '$') continue;
            std::uint8_t cs = nmea_checksum(line.substr(1));
            const int w = std::snprintf(framed, sizeof(framed), "%.*s*%02X\r\n",
                                        static_cast<int>(line.size()), line.data(), cs);
            if (w <= 0 || static_cast<std::size_t>(w) >= sizeof(framed)) continue;
            n = static_cast<std::size_t>(w);
        }

        const std::uint16_t conn = g_conn_handle.load();
        if (conn == BLE_HS_CONN_HANDLE_NONE) continue;

        // Chunk to 20-byte notifies — matches PowerFLARM BT link framing.
        // ble_gatts_notify_custom() may block this task when the controller
        // queue is full; that's the whole point of running on its own task
        // so the producer (router RX) is never stalled.
        std::size_t off = 0;
        while (off < n) {
            const std::size_t chunk = std::min(NOTIFY_CHUNK_MAX, n - off);
            struct os_mbuf* om = ble_hs_mbuf_from_flat(framed + off, chunk);
            if (!om) break;
            int rc = ble_gatts_notify_custom(conn, val_handle, om);
            if (rc != 0) break;
            off += chunk;
            ++g_notifies_sent;
        }
    }
}

}  // namespace

void start(const Config& cfg) {
    g_cfg = cfg;

    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nimble_port_init rc=%d", err);
        return;
    }

    ble_svc_gap_init();
    ble_svc_gatt_init();

    int rc = ble_svc_gap_device_name_set(cfg.device_name);
    if (rc != 0) ESP_LOGW(TAG, "device_name_set rc=%d", rc);

    rc = ble_gatts_count_cfg(s_services);
    configASSERT(rc == 0);
    rc = ble_gatts_add_svcs(s_services);
    configASSERT(rc == 0);

    ble_hs_cfg.sync_cb  = on_sync;
    ble_hs_cfg.reset_cb = on_reset;

    nimble_port_freertos_init(host_task);

    // Bounded line queue + dedicated tx task. Sized at 32 entries × 200 B
    // ≈ 6.5 KB — enough to absorb a half-second burst of FLARM+LX traffic
    // when the BLE link briefly stalls, and small enough that overflow drops
    // are visible quickly rather than hiding stale data behind a long backlog.
    g_tx_queue = xQueueCreate(QUEUE_DEPTH, sizeof(LineBuf));
    configASSERT(g_tx_queue != nullptr);
    xTaskCreate(&tx_task, "ble_nmea_tx", 4096, nullptr, 5, nullptr);

    if (cfg.mock_hz > 0) {
        xTaskCreate(&mock_nmea_task, "ble_mock_nmea", 3072, nullptr, 5, nullptr);
    }

    ESP_LOGI(TAG, "ble_nmea started: name='%s' mock_hz=%d", cfg.device_name, cfg.mock_hz);
}

void push_nmea_line(std::string_view line) {
    // Cheap fast-path early-out — no consumer means nothing to queue.
    if (g_conn_handle.load() == BLE_HS_CONN_HANDLE_NONE) return;
    if (!g_notify_enabled.load()) return;
    if (!g_tx_queue) return;
    if (line.empty() || line.size() > MAX_LINE_LEN) return;

    LineBuf lb{};
    lb.len = static_cast<std::uint16_t>(line.size());
    std::memcpy(lb.data, line.data(), line.size());
    if (xQueueSend(g_tx_queue, &lb, 0) != pdTRUE) {
        ++g_drops;
    }
}

unsigned active_connections() {
    return g_conn_handle.load() == BLE_HS_CONN_HANDLE_NONE ? 0u : 1u;
}

bool subscribed() { return g_notify_enabled.load(); }

unsigned long notifies_sent() { return g_notifies_sent.load(); }
unsigned long drop_count()    { return g_drops.load(); }

bool read_rssi(std::int8_t& out) {
    const std::uint16_t conn = g_conn_handle.load();
    if (conn == BLE_HS_CONN_HANDLE_NONE) return false;
    return ble_gap_conn_rssi(conn, &out) == 0;
}

void set_link_callback(LinkCallback cb) { g_link_cb.store(cb); }

const char* device_address() { return g_addr_str; }

const char* device_name() { return g_cfg.device_name ? g_cfg.device_name : ""; }

}  // namespace ble_nmea
