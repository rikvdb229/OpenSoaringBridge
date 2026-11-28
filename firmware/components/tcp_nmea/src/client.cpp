#include "tcp_nmea/client.hpp"

#include <cstring>
#include <span>

#include <esp_log.h>
#include <esp_timer.h>
#include <lwip/sockets.h>

#include "bincom/constants.hpp"
#include "bincom/frame_watch.hpp"
#include "flarm_session/session.hpp"
#include "port_config/app_link.hpp"
#include "session_manager/manager.hpp"

namespace tcp_nmea {

namespace {
constexpr char TAG[] = "tcp_client";
constexpr std::size_t WRITER_STACK = 3072;
constexpr std::size_t READER_STACK = 4096;
constexpr UBaseType_t WRITER_PRIO  = 6;
constexpr UBaseType_t READER_PRIO  = 6;
constexpr BaseType_t  WRITER_CORE  = 0;  // writer idles between pushes, fine on core 0
constexpr BaseType_t  READER_CORE  = 1;  // passthrough pumps bytes continuously — keep off
                                          // the lwIP/WiFi core so IDLE0 doesn't starve.
constexpr int         NMEA_INBOUND_IDLE_MS = 30000;  // drop a silent NMEA-only client after 30 s
constexpr std::int64_t WRITE_STALL_US      = 15LL * 1000 * 1000;  // peer took no bytes: it is gone
constexpr std::size_t NMEA_LINE_MAX        = 256;    // guard against unterminated junk

// Idle timeout for bincom passthrough — if neither UART nor socket delivers
// bytes for this long, we tear the session down and resume NMEA. XCSoar
// pauses bincom between the "list flights" response and the user clicking
// "Download"; 15 s was too tight (the timeout fires → MSG_EXIT → Classic
// reboots ~50 s → download frames hit a silent FLARM). 60 s gives the
// user room to pick a flight.
constexpr int PASSTHROUGH_IDLE_MS = 60000;

// An app that wants binary mode on a connection that began as NMEA first sends
// "$PFLAX" as text, then binary frames (XCSoar: one ping every 500 ms, ten
// tries). A frame start byte is only taken as binary within this time of the
// app's own $PFLAX; outside it, a stray 's' at a line start stays harmless.
constexpr std::int64_t PFLAX_ARM_US = 15LL * 1000 * 1000;

// After the app's MSG_EXIT, keep passing bytes this long so the FLARM's
// acknowledgement still reaches the app.
constexpr std::int64_t AFTER_EXIT_US = 300LL * 1000;

// The passthrough loop must really wait when there is nothing to move. A wait
// shorter than one FreeRTOS tick (10 ms at 100 Hz) rounds down to no wait at
// all: the loop then spins, and with lwIP's mutex raising its priority it kept
// instr_rx off core 1 until the task watchdog restarted the bridge (bench
// 2026-11-22, 30 s into an XCSoar flight download). One tick is the shortest
// wait that is a wait.
constexpr TickType_t PASSTHROUGH_WAIT_TICKS = 1;
const int PASSTHROUGH_WAIT_MS = static_cast<int>(portTICK_PERIOD_MS);

bool is_pflax_line(std::string_view line) {
    return line.size() >= 6 && line.substr(0, 6) == "$PFLAX"
        && (line.size() == 6 || line[6] == '*' || line[6] == ',');
}
}  // namespace

TcpClient::TcpClient(int sock,
                     std::size_t max_queue_lines,
                     session_manager::SessionManager* passthrough_mgr,
                     InboundLineCallback inbound_cb)
    : sock_(sock), max_queue_(max_queue_lines), passthrough_mgr_(passthrough_mgr),
      inbound_cb_(std::move(inbound_cb)) {
    mutex_ = xSemaphoreCreateMutex();
    wake_  = xSemaphoreCreateBinary();
    configASSERT(mutex_ && wake_);
}

TcpClient::~TcpClient() {
    if (sock_ >= 0) ::close(sock_);
    if (mutex_) vSemaphoreDelete(mutex_);
    if (wake_)  vSemaphoreDelete(wake_);
}

void TcpClient::push_line(std::string_view line) {
    xSemaphoreTake(mutex_, portMAX_DELAY);
    // Discard NMEA while a bincom passthrough is active — the router has
    // yielded UART1 anyway, but any queued lines from before the session
    // started would mix with post-session fresh NMEA in confusing ways.
    if (passthrough_active_.load()) {
        xSemaphoreGive(mutex_);
        return;
    }
    if (queue_.size() >= max_queue_) {
        queue_.pop_front();
        dropped_.fetch_add(1, std::memory_order_relaxed);
    }
    std::string buf;
    buf.reserve(line.size() + 2);
    buf.append(line.data(), line.size());
    buf.append("\r\n", 2);
    queue_.push_back(std::move(buf));
    xSemaphoreGive(mutex_);
    xSemaphoreGive(wake_);
}

void TcpClient::drain_queue_locked() {
    queue_.clear();
}

bool TcpClient::start() {
    if (running_.exchange(true)) return true;
    // The reader polls running_ between receives. abort() cannot use shutdown()
    // to wake it: that starts a normal close, which keeps the unsent data.
    const timeval poll{.tv_sec = 1, .tv_usec = 0};
    ::setsockopt(sock_, SOL_SOCKET, SO_RCVTIMEO, &poll, sizeof(poll));
    // Each task gets its own heap-allocated shared_ptr<TcpClient>, owned by
    // a unique_ptr inside the trampoline. That keeps *this* alive for the
    // task's lifetime AND releases the strong ref deterministically before
    // vTaskDelete (which would otherwise leak any locals on the dead stack).
    auto* writer_anchor = new std::shared_ptr<TcpClient>(shared_from_this());
    if (xTaskCreatePinnedToCore(&TcpClient::writer_task_trampoline,
                                "tcp_writer",
                                WRITER_STACK,
                                writer_anchor,
                                WRITER_PRIO,
                                &writer_handle_,
                                WRITER_CORE) != pdPASS) {
        delete writer_anchor;
        running_ = false;
        return false;
    }
    if (passthrough_mgr_ || inbound_cb_) {
        auto* reader_anchor = new std::shared_ptr<TcpClient>(shared_from_this());
        if (xTaskCreatePinnedToCore(&TcpClient::reader_task_trampoline,
                                    "tcp_reader",
                                    READER_STACK,
                                    reader_anchor,
                                    READER_PRIO,
                                    &reader_handle_,
                                    READER_CORE) != pdPASS) {
            delete reader_anchor;
            abort();  // the writer exits; the destructor closes the socket
            return false;
        }
    }
    return true;
}

void TcpClient::stop() {
    running_ = false;
    if (sock_ >= 0) {
        ::shutdown(sock_, SHUT_RDWR);  // unblocks writer_loop if blocked in send()
    }
    xSemaphoreGive(wake_);             // wake writer to observe running_=false
}

void TcpClient::abort() {
    abort_   = true;
    running_ = false;
    xSemaphoreGive(wake_);
}

void TcpClient::writer_task_trampoline(void* arg) {
    {
        // unique_ptr destructs at block exit — *before* vTaskDelete — so the
        // strong ref is released deterministically. Without this scoping the
        // shared_ptr would sit on the task stack until the IDLE task frees
        // the stack as raw bytes (no destructors invoked → ref leaked).
        std::unique_ptr<std::shared_ptr<TcpClient>> anchor{
            static_cast<std::shared_ptr<TcpClient>*>(arg)};
        (*anchor)->writer_loop();
    }
    vTaskDelete(nullptr);
}

void TcpClient::writer_loop() {
    ESP_LOGI(TAG, "writer up sock=%d", sock_);
    while (running_.load()) {
        // Wait for data with a short timeout so we can observe running_ regularly.
        xSemaphoreTake(wake_, pdMS_TO_TICKS(500));

        std::string line;
        while (true) {
            xSemaphoreTake(mutex_, portMAX_DELAY);
            if (queue_.empty()) {
                xSemaphoreGive(mutex_);
                break;
            }
            line = std::move(queue_.front());
            queue_.pop_front();
            xSemaphoreGive(mutex_);

            // Non-blocking, so a vanished peer cannot pin this task and its
            // queue in internal RAM until TCP gives up.
            const char*  p        = line.data();
            std::size_t  left     = line.size();
            std::int64_t progress = esp_timer_get_time();
            while (left > 0 && running_.load()) {
                const int n = ::send(sock_, p, left, MSG_DONTWAIT);
                if (n >= 0) {
                    p        += n;
                    left     -= static_cast<std::size_t>(n);
                    progress  = esp_timer_get_time();
                } else if (errno != EAGAIN && errno != EWOULDBLOCK) {
                    ESP_LOGW(TAG, "send failed sock=%d errno=%d, closing", sock_, errno);
                    abort();
                } else if (esp_timer_get_time() - progress > WRITE_STALL_US) {
                    ESP_LOGW(TAG, "sock=%d took no data for %lld s, closing", sock_,
                             static_cast<long long>(WRITE_STALL_US / 1000000));
                    abort();
                } else {
                    vTaskDelay(pdMS_TO_TICKS(50));
                }
            }
        }
    }

    ESP_LOGI(TAG, "writer exit sock=%d (dropped=%u)", sock_,
             static_cast<unsigned>(dropped_.load()));
    // Don't close the socket here — the reader task may still be blocked
    // on recv(). The reader owns the close(); writer just stops draining.
    writer_handle_ = nullptr;
    // Return normally; trampoline destroys the anchor + vTaskDelete's.
}

// ---- inbound / bincom passthrough --------------------------------------

void TcpClient::reader_task_trampoline(void* arg) {
    {
        std::unique_ptr<std::shared_ptr<TcpClient>> anchor{
            static_cast<std::shared_ptr<TcpClient>*>(arg)};
        (*anchor)->reader_loop();
    }
    vTaskDelete(nullptr);
}

void TcpClient::reader_loop() {
    ESP_LOGI(TAG, "reader up sock=%d", sock_);
    std::uint8_t buf[512];
    while (running_.load()) {
        const int n = ::recv(sock_, buf, sizeof(buf), 0);
        if (n == 0) {
            // Peer closed.
            break;
        }
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) continue;  // poll timeout
            if (running_.load()) {
                ESP_LOGW(TAG, "reader recv errno=%d sock=%d", errno, sock_);
            }
            break;
        }
        // Branch on the first inbound byte. Tightened 2026-04-26: only the
        // bincom start-of-frame byte (0x73) drops us into passthrough mode;
        // anything else (including stray CR/LF/null preambles XCSoar's FLARM
        // driver sometimes sends on TCP open) is treated as NMEA. The
        // previous "anything not `$` is bincom" rule was wedging XCSoar's
        // FLARM-port socket in a bincom session it never asked for, which
        // both starved the NMEA fan-out for that client AND tripped the
        // CPU-1 task watchdog on the hot-looping passthrough loop.
        // The NMEA accumulator silently drops non-`$` accumulated bytes
        // when a line terminator arrives, so junk preamble doesn't poison
        // anything.
        // Never in flight: the FLARM sends no traffic data in binary mode.
        if (buf[0] == bincom::START_FRAME
                && port_config::app_may_start_binary(port_config::airborne())) {
            run_passthrough_session(buf, static_cast<std::size_t>(n));
        } else {
            run_nmea_inbound(buf, static_cast<std::size_t>(n));
        }
    }

    // Tear down the socket from here (writer already stopped draining when
    // running_=false). Double-close is guarded by sock_>=0 check.
    running_ = false;
    xSemaphoreGive(wake_);  // unstick writer if it's still waiting
    if (sock_ >= 0) {
        if (abort_.load()) {
            // Linger 0 turns the close into an abort, which frees unacked data
            // at once instead of retrying a peer that is gone.
            const linger now{.l_onoff = 1, .l_linger = 0};
            ::setsockopt(sock_, SOL_SOCKET, SO_LINGER, &now, sizeof(now));
        } else {
            ::shutdown(sock_, SHUT_RDWR);
        }
        ::close(sock_);
        sock_ = -1;
    }
    ESP_LOGI(TAG, "reader exit");
    reader_handle_ = nullptr;
    // Return normally; trampoline destroys the anchor + vTaskDelete's.
}

void TcpClient::run_passthrough_session(const std::uint8_t* initial,
                                        std::size_t initial_len) {
    if (!passthrough_mgr_) return;

    // Pause NMEA broadcasts to this client and clear any stale queue so
    // post-session NMEA doesn't interleave with bincom bytes en route to
    // the client. Router is about to yield anyway.
    xSemaphoreTake(mutex_, portMAX_DELAY);
    drain_queue_locked();
    xSemaphoreGive(mutex_);
    passthrough_active_ = true;

    ESP_LOGI(TAG, "bincom passthrough sock=%d: %zu initial bytes", sock_, initial_len);

    const int sock_cap = sock_;
    const bool ok = passthrough_mgr_->run(
        [this, sock_cap, initial, initial_len](flarm_session::FlarmDevice& dev) {
            auto& tx = dev.transport();
            // Watch what the app sends, to know when it ends the session
            // itself with MSG_EXIT.
            bincom::FrameWatch watch;
            std::int64_t app_exit_us = 0;      // when the app's MSG_EXIT went out
            const auto note = [&](const std::uint8_t* p, std::size_t n) {
                for (std::size_t i = 0; i < n; ++i) {
                    if (watch.feed(p[i]) && watch.last_type() == bincom::MSG_EXIT)
                        app_exit_us = esp_timer_get_time();
                }
            };
            // Forward the first burst we already have.
            tx.write(std::span<const std::uint8_t>(initial, initial_len));
            note(initial, initial_len);

            // Pump bidirectional until the app sends MSG_EXIT, disconnects or
            // idles out.
            std::int64_t last_activity_us = esp_timer_get_time();
            std::uint8_t chunk[256];
            bool gone = false;                 // the socket no longer takes data
            while (running_.load()) {
                bool moved = false;
                if (app_exit_us != 0
                        && esp_timer_get_time() - app_exit_us > AFTER_EXIT_US) {
                    ESP_LOGI(TAG, "passthrough: app sent EXIT after %u frames",
                             static_cast<unsigned>(watch.frames()));
                    break;
                }

                // UART -> socket: read a byte with a short timeout. Accumulate
                // until the UART goes quiet (or we hit a reasonable batch
                // size), then send as one TCP write for efficiency.
                std::size_t got = 0;
                while (got < sizeof(chunk)) {
                    auto b = tx.read_byte(got == 0 ? PASSTHROUGH_WAIT_MS : 0);
                    if (!b) break;
                    chunk[got++] = *b;
                }
                if (got > 0) {
                    const char* p    = reinterpret_cast<const char*>(chunk);
                    std::size_t left = got;
                    while (left > 0 && running_.load()) {
                        const int m = ::send(sock_cap, p, left, 0);
                        if (m < 0) {
                            ESP_LOGW(TAG, "passthrough: send failed errno=%d", errno);
                            left = 0;
                            gone = true;
                            break;
                        }
                        p    += m;
                        left -= static_cast<std::size_t>(m);
                    }
                    if (gone) break;
                    moved = true;
                }

                // socket -> UART: non-blocking recv. Any bytes go straight
                // to the FLARM.
                std::uint8_t tcpchunk[256];
                const int m = ::recv(sock_cap, tcpchunk, sizeof(tcpchunk), MSG_DONTWAIT);
                if (m > 0) {
                    tx.write(std::span<const std::uint8_t>(tcpchunk, static_cast<std::size_t>(m)));
                    note(tcpchunk, static_cast<std::size_t>(m));
                    moved = true;
                } else if (m == 0) {
                    // Peer closed mid-session.
                    break;
                }
                // m < 0 with EAGAIN is normal (no data right now) — keep going.

                if (moved) {
                    last_activity_us = esp_timer_get_time();
                    // Wait one tick so lower-priority tasks on this core
                    // run. At 19200 baud about 19 bytes arrive meanwhile, which
                    // the next round moves in one piece.
                    vTaskDelay(PASSTHROUGH_WAIT_TICKS);
                } else {
                    if (esp_timer_get_time() - last_activity_us
                            > static_cast<std::int64_t>(PASSTHROUGH_IDLE_MS) * 1000) {
                        ESP_LOGI(TAG, "passthrough: idle %d ms — releasing",
                                 PASSTHROUGH_IDLE_MS);
                        break;
                    }
                    // Nothing moved: the UART read above already waited a tick.
                }
            }
            // The app left without MSG_EXIT (closed, idled out, or the bridge
            // is stopping): the FLARM is still in binary mode and would stay
            // silent. Send the EXIT for it. The session manager then waits for
            // NMEA to come back before the router gets UART1 again.
            if (app_exit_us == 0) {
                ESP_LOGW(TAG, "passthrough: no EXIT from the app (%u frames) — sending one",
                         static_cast<unsigned>(watch.frames()));
                std::uint16_t seq = 0x7F00;
                flarm_session::send_frame(tx, seq, bincom::MSG_EXIT);
            }
            return true;
        });

    // mgr.run() also sent MSG_EXIT + waited for NMEA to resume before
    // returning. So the FLARM is back to streaming NMEA by now on Classic;
    // PowerFLARM returns even faster. Either way, safe to resume fanout.
    passthrough_active_ = false;
    ESP_LOGI(TAG, "bincom passthrough sock=%d ended (session_ran=%s)",
             sock_, ok ? "yes" : "busy");
}

void TcpClient::run_nmea_inbound(const std::uint8_t* initial,
                                 std::size_t initial_len) {
    // NMEA-only client (LK8000 LX_EOS/ERA driver, nav apps that emit $GPRMB).
    // We assemble `\r\n`-terminated lines and hand them to inbound_cb_
    // (normally: submit to rmb_arbiter). We do NOT enter bincom passthrough,
    // so outbound NMEA broadcast to this client continues uninterrupted.
    if (!inbound_cb_) {
        // No sink registered — silently drain the socket so the peer isn't
        // blocked, but otherwise act as a null consumer.
        ESP_LOGD(TAG, "nmea inbound: no callback, draining sock=%d", sock_);
    }
    std::string acc;
    acc.reserve(NMEA_LINE_MAX);
    std::int64_t pflax_us = 0;   // when this app last sent $PFLAX, 0 = never
    // Takes NMEA text. Returns the index of the first byte it did not take:
    // `len` normally, or the position of a binary frame start that follows the
    // app's own $PFLAX. From there the bytes belong to a binary session.
    //
    // Until 2026-11-22 the mode was decided once, from a connection's first
    // byte. XCSoar opens with NMEA queries, so its later $PFLAX reached the
    // FLARM (which switched to binary mode) while the binary pings that
    // followed were dropped here: flight download over TCP could never work,
    // and a Classic FLARM stayed silent until it was restarted.
    auto feed = [&](const std::uint8_t* data, std::size_t len) -> std::size_t {
        for (std::size_t i = 0; i < len; ++i) {
            if (acc.empty() && data[i] == bincom::START_FRAME && passthrough_mgr_
                    && pflax_us != 0
                    && esp_timer_get_time() - pflax_us < PFLAX_ARM_US
                    && port_config::app_may_start_binary(port_config::airborne())) {
                return i;
            }
            const char c = static_cast<char>(data[i]);
            if (c == '\n' || c == '\r') {
                if (!acc.empty() && acc.front() == '$') {
                    if (is_pflax_line(acc)) pflax_us = esp_timer_get_time();
                    if (inbound_cb_) inbound_cb_(std::string_view(acc));
                }
                acc.clear();
            } else {
                if (acc.size() < NMEA_LINE_MAX) acc.push_back(c);
                else acc.clear();  // runaway — drop
            }
        }
        return len;
    };
    // True when the rest of the buffer was a binary session, which has now
    // ended: go back to reader_loop for a fresh start.
    auto take = [&](const std::uint8_t* data, std::size_t len) -> bool {
        const std::size_t used = feed(data, len);
        if (used >= len) return false;
        ESP_LOGI(TAG, "nmea inbound: binary frames after $PFLAX on sock=%d", sock_);
        run_passthrough_session(data + used, len - used);
        return true;
    };
    if (take(initial, initial_len)) return;

    std::int64_t last_byte_us = esp_timer_get_time();
    std::uint8_t buf[256];
    while (running_.load()) {
        const int n = ::recv(sock_, buf, sizeof(buf), MSG_DONTWAIT);
        if (n > 0) {
            if (take(buf, static_cast<std::size_t>(n))) return;
            last_byte_us = esp_timer_get_time();
        } else if (n == 0) {
            break;  // peer closed
        } else {
            // Would block. If we've been silent long enough, drop back to
            // reader_loop so a fresh mode decision can be made if the peer
            // eventually sends bincom bytes (it shouldn't — once NMEA, always
            // NMEA — but this guards against confused clients too).
            if (esp_timer_get_time() - last_byte_us
                    > static_cast<std::int64_t>(NMEA_INBOUND_IDLE_MS) * 1000) {
                ESP_LOGI(TAG, "nmea inbound: idle %d ms sock=%d", NMEA_INBOUND_IDLE_MS, sock_);
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
}

}  // namespace tcp_nmea
