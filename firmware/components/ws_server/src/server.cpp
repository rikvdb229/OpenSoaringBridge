#include "ws_server/server.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>

#include "telemetry/nav.hpp"
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <lwip/sockets.h>

#include "ws_server/archive_progress.hpp"
#include "ws_server/ddb_lookup.hpp"
#include "charge_port/charge_port.hpp"

namespace ws_server {

ArchiveProgress& archive_progress() {
    static ArchiveProgress instance;
    return instance;
}

namespace {

constexpr char TAG[] = "ws_server";

// Send pipeline:
//
//   broadcaster_task / router / rf_test
//        |  broadcast(): one frame built in PSRAM, a reference queued per client
//        v
//   per-client ring of frame references  -->  sender_task  -->  socket
//
// One task serves every client with non-blocking sends, so a dead peer costs
// nothing beyond its ring of references. It keeps a byte offset into the frame
// at the head of each ring, because a non-blocking send can stop mid-frame.
// When a peer's ring fills, the oldest frame not yet started is dropped:
// freshest data wins. A peer that takes no bytes for kStallLimitUs is closed.
//
// Earlier designs each failed on a dead peer. A serial blocking loop froze
// everyone for send_wait_timeout (2026-05-03). A task per client blocked for up
// to 30 s holding its stack and its own copy of up to 32 frames in internal
// RAM. With several dead peers that RAM ran out, new clients were refused, and
// closing a socket during a blocked send stalled httpd itself (2026-11-05).
constexpr std::size_t  kClientQueueDepth = 16;   // frame references, not copies
constexpr std::int64_t kStallLimitUs     = 15LL * 1000 * 1000;
constexpr TickType_t   kSenderTick       = pdMS_TO_TICKS(100);  // retries a full socket
constexpr UBaseType_t  kSenderPrio       = 4;    // == broadcaster_task priority

// A complete WS text frame, header included, shared by every client's ring.
struct Frame {
    std::uint8_t* data = nullptr;
    std::size_t   len  = 0;
    ~Frame() { heap_caps_free(data); }
};
using FramePtr = std::shared_ptr<const Frame>;

struct ClientSlot {
    int          fd          = -1;
    std::int64_t added_at_us = 0;       // picks who is replaced when full
    std::int64_t progress_us = 0;       // last time the peer took bytes, or had none pending
    std::array<FramePtr, kClientQueueDepth> ring{};
    std::size_t  head        = 0;
    std::size_t  count       = 0;
    std::size_t  sent        = 0;       // bytes of the head frame already written
    bool         sending     = false;   // head frame is being written right now
    unsigned long dropped    = 0;       // ring-overflow drops
};

struct State {
    httpd_handle_t                server = nullptr;
    telemetry::Telemetry*         tel    = nullptr;
    rmb_arbiter::Arbiter*         arb    = nullptr;
    Config                        cfg{};

    // Client registry. Fixed-capacity slot array; fd<0 = empty. mu is held
    // only for short ring updates, because the router takes it on its hot path.
    std::mutex                    mu;
    std::vector<ClientSlot>       fds;     // sized to cfg.max_clients

    // Held across every send() and every removal, always before mu, so a
    // socket can never be closed while it is being written.
    std::mutex                    send_mu;
    TaskHandle_t                  sender = nullptr;

    // NMEA ring buffer. Drained every cfg.nmea_flush_ms by broadcaster task.
    std::mutex                    ring_mu;
    std::deque<std::string>       ring;

    // Diagnostics.
    std::atomic<unsigned long>    queued{0};
    std::atomic<unsigned long>    dropped{0};
    std::atomic<unsigned long>    non_ascii{0};   // see broadcast_nmea() / iPhone Safari WS bug

    bool attached = false;
};

State g;

// ---- JSON helpers (avoid pulling cJSON here — http_api already has it;
// we only emit, never parse) -------------------------------------------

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

// ---- frames ------------------------------------------------------------

FramePtr make_frame(std::string_view payload) {
    std::uint8_t head[4] = {0x81, 0, 0, 0};   // FIN + text
    std::size_t  head_len = 2;
    if (payload.size() < 126) {
        head[1] = static_cast<std::uint8_t>(payload.size());
    } else if (payload.size() <= 0xFFFF) {
        head[1] = 126;
        head[2] = static_cast<std::uint8_t>(payload.size() >> 8);
        head[3] = static_cast<std::uint8_t>(payload.size() & 0xFF);
        head_len = 4;
    } else {
        return nullptr;   // nothing we send is near 64 KB
    }
    auto* data = static_cast<std::uint8_t*>(heap_caps_malloc_prefer(
        head_len + payload.size(), 2, MALLOC_CAP_SPIRAM, MALLOC_CAP_DEFAULT));
    if (!data) return nullptr;
    std::memcpy(data, head, head_len);
    std::memcpy(data + head_len, payload.data(), payload.size());
    auto frame = std::make_shared<Frame>();
    frame->data = data;
    frame->len  = head_len + payload.size();
    return frame;
}

// Caller holds g.mu.
void clear_slot(ClientSlot& slot) {
    slot = ClientSlot{};
}

// Caller holds g.mu. Queues one reference, dropping the oldest frame not yet
// started when the ring is full. A started frame must finish, or the stream
// would lose its framing.
void enqueue(ClientSlot& slot, const FramePtr& frame) {
    if (slot.count == kClientQueueDepth) {
        const bool head_pinned = slot.sent > 0 || slot.sending;
        const std::size_t victim = head_pinned ? 1 : 0;
        for (std::size_t i = victim; i + 1 < slot.count; ++i) {
            slot.ring[(slot.head + i) % kClientQueueDepth] =
                std::move(slot.ring[(slot.head + i + 1) % kClientQueueDepth]);
        }
        --slot.count;
        ++slot.dropped;
        if (slot.dropped == 1 || (slot.dropped & 0x3F) == 0) {
            ESP_LOGW(TAG, "fd=%d ring overflow (dropped=%lu)", slot.fd, slot.dropped);
        }
    }
    slot.ring[(slot.head + slot.count) % kClientQueueDepth] = frame;
    ++slot.count;
}

// ---- client registry ---------------------------------------------------

bool add_client(int fd) {
    const std::int64_t now = esp_timer_get_time();
    // Replay every DDB entry resolved earlier this session. Covers the
    // boot-race case where the bridge sees PFLAA, kicks off the SD scan, and
    // finishes resolving before the first browser connects: without this the
    // resolve would be sent to zero clients and lost.
    std::vector<FramePtr> replay;
    for (const auto& p : ddb_lookup_resolved_payloads()) {
        if (auto f = make_frame(p)) replay.push_back(std::move(f));
    }

    std::lock_guard<std::mutex> lk(g.mu);
    for (auto& slot : g.fds) {
        if (slot.fd >= 0) continue;
        clear_slot(slot);
        slot.fd          = fd;
        slot.added_at_us = now;
        slot.progress_us = now;
        for (const auto& f : replay) enqueue(slot, f);
        return true;
    }
    return false;  // full
}

// The longest-connected client, or -1 when there is none.
int oldest_client() {
    std::lock_guard<std::mutex> lk(g.mu);
    int          fd     = -1;
    std::int64_t oldest = 0;
    for (const auto& slot : g.fds) {
        if (slot.fd >= 0 && (fd < 0 || slot.added_at_us < oldest)) {
            fd     = slot.fd;
            oldest = slot.added_at_us;
        }
    }
    return fd;
}

// Makes the coming close an abort. A plain close leaves unacked data in
// internal RAM while TCP retries a peer that is gone.
void abort_on_close(int fd) {
    const linger now{.l_onoff = 1, .l_linger = 0};
    setsockopt(fd, SOL_SOCKET, SO_LINGER, &now, sizeof(now));
}

// Takes send_mu, so when this returns nothing is writing to fd.
void remove_client(int fd) {
    std::lock_guard<std::mutex> send_lk(g.send_mu);
    std::lock_guard<std::mutex> lk(g.mu);
    for (auto& slot : g.fds) {
        if (slot.fd == fd) {
            clear_slot(slot);
            return;
        }
    }
}

// ---- send --------------------------------------------------------------

// Writes as much as the socket takes. Returns false when the client is dead.
// Caller holds g.send_mu.
bool service_slot(std::size_t index, std::int64_t now) {
    while (true) {
        FramePtr    frame;
        int         fd;
        std::size_t offset;
        {
            std::lock_guard<std::mutex> lk(g.mu);
            ClientSlot& slot = g.fds[index];
            if (slot.fd < 0) return true;
            if (slot.count == 0) {
                slot.progress_us = now;
                return true;
            }
            frame        = slot.ring[slot.head];
            fd           = slot.fd;
            offset       = slot.sent;
            slot.sending = true;
        }

        const int  n     = ::send(fd, frame->data + offset, frame->len - offset, MSG_DONTWAIT);
        const int  err   = errno;
        const bool full  = n < 0 && (err == EAGAIN || err == EWOULDBLOCK);

        std::lock_guard<std::mutex> lk(g.mu);
        ClientSlot& slot = g.fds[index];
        slot.sending = false;
        if (n < 0 && !full) {
            ESP_LOGW(TAG, "fd=%d send errno=%d, closing client", fd, err);
            return false;
        }
        if (full) {
            if (now - slot.progress_us <= kStallLimitUs) return true;
            ESP_LOGW(TAG, "fd=%d took no data for %lld s, closing client", fd,
                     static_cast<long long>(kStallLimitUs / 1000000));
            return false;
        }
        slot.progress_us = now;
        slot.sent += static_cast<std::size_t>(n);
        if (slot.sent == frame->len) {
            slot.ring[slot.head].reset();
            slot.head = (slot.head + 1) % kClientQueueDepth;
            --slot.count;
            slot.sent = 0;
        }
    }
}

void sender_task(void* /*arg*/) {
    while (true) {
        ulTaskNotifyTake(pdTRUE, kSenderTick);
        const std::int64_t now = esp_timer_get_time();
        std::vector<int>   dead;
        {
            std::lock_guard<std::mutex> send_lk(g.send_mu);
            for (std::size_t i = 0; i < g.fds.size(); ++i) {
                if (service_slot(i, now)) continue;
                std::lock_guard<std::mutex> lk(g.mu);
                dead.push_back(g.fds[i].fd);
                clear_slot(g.fds[i]);
            }
        }
        for (const int fd : dead) {
            abort_on_close(fd);
            httpd_sess_trigger_close(g.server, fd);
        }
    }
}

// Queues one payload for every connected client. Never blocks on a peer, so
// the router can call this from its read path.
void broadcast(const std::string& payload, const char* /*topic*/) {
    if (connected_clients() == 0) return;
    const FramePtr frame = make_frame(payload);
    if (!frame) {
        g.dropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    {
        std::lock_guard<std::mutex> lk(g.mu);
        for (auto& slot : g.fds) {
            if (slot.fd >= 0) enqueue(slot, frame);
        }
    }
    if (g.sender) xTaskNotifyGive(g.sender);
}

// ---- broadcaster task --------------------------------------------------

std::string build_status_json(std::int64_t now_us) {
    // A position that stopped arriving is reported as no fix, not as the last
    // one for ever (bench 2026-11-23: a fix and 8 satellites shown all through
    // a download session).
    const auto s = telemetry::drop_stale_fix(g.tel->state(), esp_timer_get_time());
    const bool bincom = g.cfg.bincom_active && g.cfg.bincom_active();
    const auto link = g.tel->classify_link(now_us, bincom);
    const char* link_str =
        link == telemetry::LinkMode::Nmea  ? "NMEA" :
        link == telemetry::LinkMode::Bincom ? "BINCOM" : "OFFLINE";

    const char* rmb_src    = "none";
    bool        force_brdg = false;
    if (g.arb) {
        const auto pick = g.arb->pick(now_us);
        rmb_src    = rmb_arbiter::source_name(pick.source);
        force_brdg = g.arb->force_bridge();
    }

    const auto chg = charge_port::status();
    const std::string chg_json = charge_port::to_json(chg);

    char body[896];
    std::snprintf(body, sizeof(body),
        R"({"topic":"status","ts":%lld,"data":{)"
        R"("link":"%s","nmea_lines":%llu,"last_line_age_ms":%lld,)"
        R"("gps":{"fix":%d,"sats":%d,"hdop":%.2f,"lat":%.6f,"lon":%.6f,"alt_m":%.1f,"track":%.1f,"gs_kt":%.1f},)"
        R"("flarm":{"alarm":%d,"rx":%d,"tx":%d,"power_ok":%d,"baud":%d,"auto":%s,"auto_changed":%s},)"
        R"("charge_fault":%s,"charge":%s,)"
        R"("rmb":{"source":"%s","force_bridge":%s},)"
        R"("clients":%u}})",
        static_cast<long long>(now_us / 1000),
        link_str,
        static_cast<unsigned long long>(s.nmea_lines_total),
        s.nmea_lines_total == 0 ? -1LL : (now_us - s.last_line_us) / 1000LL,
        s.gps_fix_quality, s.gps_sats, s.gps_hdop,
        s.lat_deg, s.lon_deg, s.alt_m, s.track_deg, s.gs_knots,
        s.pflau_alarm, s.pflau_rx_count, s.pflau_tx, s.pflau_power_ok,
        s.flarm_baud_active,
        s.flarm_baud_detected ? "true" : "false",
        s.flarm_baud_changed  ? "true" : "false",
        chg.fault ? "true" : "false", chg_json.c_str(),
        rmb_src, force_brdg ? "true" : "false",
        connected_clients());
    return body;
}

std::string drain_nmea_json(std::int64_t now_us) {
    std::vector<std::string> lines;
    {
        std::lock_guard<std::mutex> lk(g.ring_mu);
        if (g.ring.empty()) return std::string{};
        lines.reserve(g.ring.size());
        while (!g.ring.empty()) {
            lines.push_back(std::move(g.ring.front()));
            g.ring.pop_front();
        }
    }
    std::string out;
    out.reserve(64 + lines.size() * 80);
    char head[64];
    std::snprintf(head, sizeof(head),
                  R"({"topic":"nmea","ts":%lld,"lines":[)",
                  static_cast<long long>(now_us / 1000));
    out.append(head);
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (i > 0) out.push_back(',');
        append_json_string(out, lines[i]);
    }
    out.append("]}");
    return out;
}

std::string build_archive_progress_json(std::int64_t now_us) {
    auto& prog = archive_progress();
    char body[224];
    std::snprintf(body, sizeof(body),
        R"({"topic":"archive","ts":%lld,"data":{)"
        R"("active":%s,"total":%d,"completed":%d,"index":%d,"percent":%d}})",
        static_cast<long long>(now_us / 1000),
        prog.active.load() ? "true" : "false",
        prog.total_files.load(),
        prog.completed_files.load(),
        prog.current_index.load(),
        prog.current_percent.load());
    return body;
}

void broadcaster_task(void* /*arg*/) {
    const TickType_t period = pdMS_TO_TICKS(g.cfg.status_push_ms);
    // Stagger the first push so we don't race the httpd_start completion.
    vTaskDelay(pdMS_TO_TICKS(1000));
    // Bounded local copy of the last-emitted archive epoch so we can detect
    // mid-download activity at a higher cadence than the status period.
    std::uint32_t last_archive_epoch = 0;
    bool          last_archive_active = false;
    while (true) {
        if (connected_clients() > 0) {
            const std::int64_t now_us = esp_timer_get_time();
            const std::string  status = build_status_json(now_us);
            broadcast(status, "status");
            std::string nmea = drain_nmea_json(now_us);
            if (!nmea.empty()) broadcast(nmea, "nmea");

            // Archive progress: emit whenever the singleton's epoch changes
            // OR the session just transitioned active → idle, so the client
            // sees the final 0/100 frame. Piggy-backing on this 500 ms tick
            // keeps the broadcast rate bounded but fast enough for a smooth
            // progress bar (IGC downloads take 10-30 s on a real flight).
            auto& prog = archive_progress();
            const std::uint32_t cur_epoch = prog.epoch.load();
            const bool          cur_active = prog.active.load();
            if (cur_epoch != last_archive_epoch ||
                cur_active != last_archive_active) {
                ESP_LOGI(TAG, "archive tick: epoch %lu->%lu active=%d pct=%d clients=%u",
                         static_cast<unsigned long>(last_archive_epoch),
                         static_cast<unsigned long>(cur_epoch),
                         cur_active ? 1 : 0,
                         prog.current_percent.load(),
                         connected_clients());
                broadcast(build_archive_progress_json(now_us), "archive");
                last_archive_epoch  = cur_epoch;
                last_archive_active = cur_active;
            }
        } else {
            // No subscribers — throw away anything that accumulated so we
            // don't waste RAM on unread history.
            std::lock_guard<std::mutex> lk(g.ring_mu);
            g.ring.clear();
        }
        vTaskDelay(period);
    }
}

// ---- URI handler -------------------------------------------------------

esp_err_t ws_handler(httpd_req_t* req) {
    if (req->method == HTTP_GET) {
        // Upgrade handshake. esp_http_server does the RFC 6455 dance when
        // is_websocket=true; we just register the fd.
        const int fd = httpd_req_to_sockfd(req);
        if (!add_client(fd)) {
            // Every slot taken. A client that lost WiFi keeps its slot until
            // it stalls out, and the page just opened is the one someone is
            // looking at, so it replaces the longest-connected client.
            const int oldest = oldest_client();
            if (oldest >= 0) {
                ESP_LOGW(TAG, "client fd=%d replaces oldest fd=%d", fd, oldest);
                remove_client(oldest);
                abort_on_close(oldest);
                httpd_sess_trigger_close(g.server, oldest);
            }
            if (oldest < 0 || !add_client(fd)) {
                ESP_LOGW(TAG, "client fd=%d rejected", fd);
                return ESP_FAIL;
            }
        }
        ESP_LOGI(TAG, "client fd=%d connected (%u/%d)",
                 fd, connected_clients(), g.cfg.max_clients);
        return ESP_OK;
    }

    // Subsequent frames from the client — we don't expect any but handle
    // close frames so clients disconnect cleanly.
    httpd_ws_frame_t frame = {};
    frame.type = HTTPD_WS_TYPE_TEXT;
    esp_err_t rc = httpd_ws_recv_frame(req, &frame, 0);
    if (rc != ESP_OK) return rc;

    // Cap the inbound payload aggressively. We don't implement any inbound
    // topic and a malicious client could otherwise OOM the device by sending
    // a frame with a multi-megabyte length header. 4 KB is generous for the
    // (currently empty) inbound protocol surface and keeps the buffer well
    // below any realistic heap-pressure threshold.
    constexpr std::size_t kMaxInboundFrame = 4 * 1024;
    if (frame.len > kMaxInboundFrame) {
        const int fd = httpd_req_to_sockfd(req);
        ESP_LOGW(TAG, "fd=%d oversized ws frame (len=%u > %zu) — dropping client",
                 fd, frame.len, kMaxInboundFrame);
        remove_client(fd);
        return ESP_FAIL;
    }

    if (frame.len > 0) {
        std::vector<std::uint8_t> buf(frame.len + 1);
        frame.payload = buf.data();
        rc = httpd_ws_recv_frame(req, &frame, frame.len);
        if (rc == ESP_OK) {
            buf[frame.len] = 0;
            // We don't implement any inbound topics yet; just log for now.
            ESP_LOGD(TAG, "recv frame type=%d len=%u text=%s",
                     frame.type, frame.len, reinterpret_cast<const char*>(buf.data()));
        }
    }

    if (frame.type == HTTPD_WS_TYPE_CLOSE) {
        const int fd = httpd_req_to_sockfd(req);
        remove_client(fd);
        ESP_LOGI(TAG, "client fd=%d close frame", fd);
    }
    return ESP_OK;
}

}  // namespace

// ---- public API --------------------------------------------------------

void attach(httpd_handle_t server, telemetry::Telemetry& tel,
            rmb_arbiter::Arbiter* arb, const Config& cfg) {
    if (g.attached) {
        ESP_LOGW(TAG, "attach called twice — ignoring");
        return;
    }
    g.server   = server;
    g.tel      = &tel;
    g.arb      = arb;
    g.cfg      = cfg;
    g.fds.assign(static_cast<std::size_t>(cfg.max_clients), ClientSlot{});
    g.attached = true;

    httpd_uri_t uri = {};
    uri.uri          = "/ws";
    uri.method       = HTTP_GET;
    uri.handler      = ws_handler;
    uri.user_ctx     = nullptr;
    uri.is_websocket = true;
    uri.handle_ws_control_frames = true;
    uri.supported_subprotocol    = nullptr;
    const esp_err_t rc = httpd_register_uri_handler(server, &uri);
    if (rc != ESP_OK) {
        ESP_LOGE(TAG, "register /ws rc=%d", rc);
        g.attached = false;
        return;
    }

    xTaskCreate(&sender_task, "ws_tx", 4096, nullptr, kSenderPrio, &g.sender);
    // Peak use is about 3.5 KB, mostly the status frame built on the stack.
    xTaskCreate(&broadcaster_task, "ws_push", 5120, nullptr, 4, nullptr);
    // Bridge-side OGN-DDB resolver. Replaces the old 2 MB-per-page-load
    // client fetch with on-demand JSON scans of the SD-resident DDB,
    // emitting WS topic "ddb" once per first-seen aircraft.
    ddb_lookup_init("/sdcard/ddb");
    ESP_LOGI(TAG, "attached on /ws (max_clients=%d, status=%dms, nmea_flush=%dms)",
             cfg.max_clients, cfg.status_push_ms, cfg.nmea_flush_ms);
}

void broadcast_nmea(std::string_view line) {
    if (!g.attached) return;
    // Drop silently when nothing's listening — see broadcaster_task's
    // empty-ring drain path; we still account it so we can surface the
    // diagnostic if someone asks.
    g.queued.fetch_add(1, std::memory_order_relaxed);

    // Hook bridge-side DDB resolution off the same hot path that already
    // sees every NMEA line. Extract the 6-hex aircraft id from $PFLAA
    // field 6 (`$PFLAA,<level>,<n>,<e>,<vert>,<idtype>,<ID>,...`) and
    // hand it to the lookup worker. The worker dedups via its seen-set,
    // so re-sending the same id every tick is cheap (one mutex + one
    // hashtable contains). Keeps the heavy file scan completely off
    // this task. Replaces the old client-side 2 MB DDB fetch.
    if (line.size() > 7 && line.compare(0, 7, "$PFLAA,") == 0) {
        // Find the 6th comma and the 7th — bracket the ID field.
        std::size_t comma_idx = 0;
        std::size_t pos = 0;
        std::size_t id_start = std::string_view::npos;
        std::size_t id_end   = std::string_view::npos;
        for (; pos < line.size(); ++pos) {
            if (line[pos] != ',') continue;
            ++comma_idx;
            if (comma_idx == 6) id_start = pos + 1;
            else if (comma_idx == 7) { id_end = pos; break; }
        }
        if (id_start != std::string_view::npos &&
            id_end   != std::string_view::npos &&
            id_end   >  id_start) {
            ddb_lookup_request(line.substr(id_start, id_end - id_start));
        }
    }

    // iOS Safari closes a WS text frame containing invalid UTF-8 (RFC 6455
    // §5.6). NMEA 0183 is pure printable ASCII by spec; anything outside
    // [0x09, 0x7E] in this stream is line noise (UART glitch, leaked bincom
    // byte, etc.). Phase A: log and count, do not strip — H1 trip-wire.
    for (std::size_t i = 0; i < line.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(line[i]);
        if (c < 0x09 || (c > 0x09 && c < 0x20) || c > 0x7E) {
            g.non_ascii.fetch_add(1, std::memory_order_relaxed);
            ESP_LOGW(TAG, "non-ascii byte 0x%02x at pos %zu in nmea line: %.*s",
                     c, i, static_cast<int>(std::min<std::size_t>(line.size(), 40)),
                     line.data());
            break;
        }
    }

    std::lock_guard<std::mutex> lk(g.ring_mu);
    if (static_cast<int>(g.ring.size()) >= g.cfg.nmea_ring_size) {
        g.ring.pop_front();
        g.dropped.fetch_add(1, std::memory_order_relaxed);
    }
    g.ring.emplace_back(line);
}

void broadcast_nmea_tagged(unsigned port, bool tx, std::string_view line) {
    if (!g.attached) return;
    std::string out;
    out.reserve(48 + line.size());
    char head[72];
    std::snprintf(head, sizeof(head),
                  R"({"topic":"mon","port":%u,"dir":"%s","line":)",
                  port, tx ? "tx" : "rx");
    out.append(head);
    append_json_string(out, line);   // emits the quoted, escaped string
    out.push_back('}');
    broadcast(out, "mon");
}

void broadcast_ddb_payload(std::string_view payload) {
    if (!g.attached) return;
    // Reuse the periodic broadcaster's enqueue path: same per-client
    // queue, same drop-oldest overflow policy. broadcast() takes a
    // `const std::string&` so we materialise once (small allocation,
    // <200 bytes typical) and let the per-slot copies happen inside.
    const std::string buf{payload};
    broadcast(buf, "ddb");
}

void broadcast_rf(std::string_view json) {
    if (!g.attached || connected_clients() == 0) return;
    std::string frame = R"({"topic":"rf","data":)";
    frame.append(json);
    frame += '}';
    broadcast(frame, "rf");
}

void on_session_closed(int fd) {
    if (g.attached) remove_client(fd);
}

unsigned connected_clients() {
    std::lock_guard<std::mutex> lk(g.mu);
    unsigned n = 0;
    for (const auto& slot : g.fds) if (slot.fd >= 0) ++n;
    return n;
}

unsigned long lines_queued_total()    { return g.queued.load(std::memory_order_relaxed); }
unsigned long lines_dropped_total()   { return g.dropped.load(std::memory_order_relaxed); }
unsigned long non_ascii_seen_total()  { return g.non_ascii.load(std::memory_order_relaxed); }

}  // namespace ws_server
