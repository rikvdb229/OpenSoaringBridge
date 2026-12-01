#include "router/router.hpp"
#include "port_config/baud_hunt.hpp"
#include "port_config/port_config.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <span>
#include <string>
#include <string_view>

#include <esp_log.h>
#include <esp_task_wdt.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include "nmea/checksum.hpp"
#include "nmea/line_reader.hpp"
#include "nmea/pflac_ack.hpp"
#include "session_manager/manager.hpp"

namespace router {

namespace {

constexpr char TAG[] = "router";

constexpr BaseType_t  UART_CORE          = 1;
constexpr UBaseType_t FLARM_RX_PRIORITY  = 10;
constexpr UBaseType_t INSTR_RX_PRIORITY  = 9;
constexpr std::size_t RX_STACK_BYTES     = 4096;
constexpr int         READ_TIMEOUT_MS    = 50;

// Hard ceiling on how long any send_and_wait_pflac caller will wait to
// *acquire* the request slot, regardless of their own timeout_ms. The
// round-trip itself still uses the caller's full timeout — this only
// caps the arbitration wait, so a long-running operation in flight
// (e.g. a 30 s CLEARMEM wipe) returns fast-Busy to subsequent callers
// instead of letting them stack up behind it. Without this an HTTP
// settings read could block ~31 s if it landed during a wipe.
constexpr int         REQ_MUTEX_MAX_WAIT_MS = 3000;

// Diagnostic byte-tap on UART1. Logs every line written to / read from the
// FLARM data port at INFO level when enabled. Used to debug XCSoar→FLARM
// PFLAC,S round-trips (e.g. task declaration that "succeeds" but doesn't
// persist) by comparing the bridge's view of the wire against a direct
// USB-serial capture. Off in production — even at FLARM's ~10 Hz NMEA rate
// the log volume on a busy bench is tolerable, but the noise hurts normal
// monitor sessions. Flipped at runtime via /api/debug/uart-trace; persisted
// in NVS (cfb_cfg:uart1_trace) and applied at boot.
std::atomic<bool> g_uart1_byte_trace{false};

// LX160 echoes our TX back on the same RS232 wire. At 4800 Bd the echo
// arrives 1.0–1.2 s after we sent the line (bench 2026-11-10; the old 250 ms
// window never matched). 2.5 s covers that with margin, and EchoSlot keeps
// the last few sentences per type because the next second's line has gone
// out before the echo arrives. Only byte-identical lines match, and fix
// sentences carry the UTC time, so a genuine instrument line is not dropped.
constexpr std::int64_t ECHO_WINDOW_US    = 2'500'000;

enum class EchoableKind { None, Gga, Rmc, Rmb };

EchoableKind classify_echoable(std::string_view line) {
    if (line.size() < 6 || line[0] != '$') return EchoableKind::None;
    const std::string_view type = line.substr(3, 3);
    if (type == "GGA") return EchoableKind::Gga;
    if (type == "RMC") return EchoableKind::Rmc;
    if (type == "RMB") return EchoableKind::Rmb;
    return EchoableKind::None;
}

std::string_view strip_crlf(std::string_view s) {
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n'))
        s.remove_suffix(1);
    return s;
}

// Position, waypoint and FLARM status lines (PFLAU carries the collision
// alarm) may use the whole send budget of an instrument port; everything else
// must leave room for them (port_config::TxBudget).
bool is_essential_for_instr(std::string_view line) {
    return (port_config::sentence_class(line)
            & (port_config::kPassGga | port_config::kPassRmc | port_config::kPassRmb
               | port_config::kPassPflau)) != 0;
}

// Send one line to an instrument port. Never waits: when the port has too much
// waiting already the line is dropped and false is returned. The FLARM reader
// calls this, and it also feeds the apps, so it must not be held up by a slow
// instrument wire (bench 2026-11-22: a 9600 baud port cut the app stream to
// 960 bytes/s and made the position 2 to 5 s late).
bool forward_line_to_uart(uart_bus::UartBus& uart, std::string_view line) {
    // Re-append \r\n — LineReader strips it on pop.
    char buf[288];
    const std::size_t n = std::min(line.size(), sizeof(buf) - 2);
    std::memcpy(buf, line.data(), n);
    buf[n]     = '\r';
    buf[n + 1] = '\n';
    return uart.write_line(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(buf), n + 2),
        is_essential_for_instr(line));
}

std::string upper_copy(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return out;
}

}  // namespace

void set_uart1_byte_trace(bool enabled) noexcept {
    g_uart1_byte_trace.store(enabled, std::memory_order_relaxed);
}

bool uart1_byte_trace_enabled() noexcept {
    return g_uart1_byte_trace.load(std::memory_order_relaxed);
}

Router::Router(uart_bus::UartBus& flarm,
               uart_bus::UartBus& instr,
               tcp_nmea::LineSink* flarm_sink,
               tcp_nmea::LineSink* lx_sink,
               session_manager::SessionManager* session_mgr,
               int instr_baud,
               std::uint16_t instr_pass_mask)
    : flarm_(flarm), instr_(instr),
      flarm_sink_(flarm_sink), lx_sink_(lx_sink),
      session_mgr_(session_mgr),
      instr_baud_(instr_baud),
      instr_pass_mask_(instr_pass_mask) {
    req_mutex_   = xSemaphoreCreateMutex();
    req_sem_     = xSemaphoreCreateBinary();
    tx_mutex_    = xSemaphoreCreateMutex();
    multi_guard_ = xSemaphoreCreateMutex();
    echo_mutex_  = xSemaphoreCreateMutex();
    configASSERT(req_mutex_ && req_sem_ && tx_mutex_ && multi_guard_ && echo_mutex_);
}

Router::~Router() {
    if (req_mutex_)   vSemaphoreDelete(req_mutex_);
    if (req_sem_)     vSemaphoreDelete(req_sem_);
    if (tx_mutex_)    vSemaphoreDelete(tx_mutex_);
    if (multi_guard_) vSemaphoreDelete(multi_guard_);
    if (echo_mutex_)  vSemaphoreDelete(echo_mutex_);
}

void Router::set_line_observer(LineObserver observer) {
    // Only safe to call before start() — otherwise the flarm_rx task could
    // race the assignment. Router lifecycle is single-threaded at setup.
    line_observer_ = std::move(observer);
}

void Router::set_lx_line_observer(LineObserver observer) {
    lx_line_observer_ = std::move(observer);
}

void Router::start() {
    if (running_.exchange(true)) {
        ESP_LOGW(TAG, "Router::start called twice — ignoring");
        return;
    }
    xTaskCreatePinnedToCore(&Router::flarm_rx_task, "flarm_rx", RX_STACK_BYTES,
                            this, FLARM_RX_PRIORITY, &flarm_rx_handle_, UART_CORE);
    xTaskCreatePinnedToCore(&Router::instr_rx_task, "instr_rx", RX_STACK_BYTES,
                            this, INSTR_RX_PRIORITY, &instr_rx_handle_, UART_CORE);
    // V3β.2: INSTR2 RX surfacing — only when INSTR2 is configured as an
    // instrument input (set_secondary_instr_sink called with a non-null sink).
    if (instr2_bus_ && instr2_sink_) {
        xTaskCreatePinnedToCore(&Router::instr2_rx_task, "instr2_rx",
                                RX_STACK_BYTES, this, INSTR_RX_PRIORITY,
                                &instr2_rx_handle_, UART_CORE);
    }
    ESP_LOGI(TAG, "Router started (line-aware fan-out, flarm_sink=%s, lx_sink=%s, "
             "instr2_rx=%s)",
             flarm_sink_ ? "yes" : "no",
             lx_sink_    ? "yes" : "no",
             (instr2_bus_ && instr2_sink_) ? "yes" : "no");
}

void Router::stop() {
    running_ = false;
    while (flarm_rx_handle_ || instr_rx_handle_ || instr2_rx_handle_) {
        vTaskDelay(pdMS_TO_TICKS(READ_TIMEOUT_MS * 2));
    }
}

void Router::flarm_rx_task(void* arg) {
    auto* self = static_cast<Router*>(arg);
    nmea::LineReader reader;
    std::uint8_t buf[256];
    std::size_t  lines = 0;
    std::size_t  bytes = 0;
    TickType_t   last_report = xTaskGetTickCount();

    // Finds the FLARM's rate again when bytes arrive but no valid sentence does.
    port_config::BaudHunt hunt(self->flarm_.baud());
    const auto apply_baud = [&](int baud) {
        if (baud <= 0 || self->flarm_.baud() == baud) return;
        ESP_LOGI(TAG, "FLARM baud search: trying %d", baud);
        self->flarm_.set_baud(baud);
        vTaskDelay(pdMS_TO_TICKS(50));
        self->flarm_.flush_rx();
        reader = nmea::LineReader{};
    };

    esp_task_wdt_add(nullptr);
    while (self->running_.load()) {
        esp_task_wdt_reset();
        // A FLARM session parks this task for minutes, which is not a hang.
        if (self->session_mgr_ && self->session_mgr_->session_in_progress()) {
            esp_task_wdt_delete(nullptr);
            self->session_mgr_->yield_if_requested();
            esp_task_wdt_add(nullptr);
            apply_baud(hunt.reset(esp_timer_get_time()));
        }

        const std::size_t n = self->flarm_.read(buf, sizeof(buf), READ_TIMEOUT_MS);
        std::size_t valid_now = 0;
        if (n > 0) {
            bytes += n;
            reader.push(std::span<const std::uint8_t>(buf, n));
            while (auto line = reader.pop_line()) {
                ++lines;
                ++valid_now;
                if (g_uart1_byte_trace.load(std::memory_order_relaxed)) {
                    ESP_LOGI(TAG, "RX UART1: %.*s",
                             static_cast<int>(line->size()), line->data());
                }
                if (self->try_match_pending(*line)) {
                    // Consumed by a pending send_and_wait_pflac caller; do
                    // not fan out — the ack is private to the requester. The
                    // monitor still shows it: the request is shown going out,
                    // and the answer is what tells a refusal from a timeout.
                    self->emit_monitor(0, /*tx=*/false, *line);
                    continue;
                }
                if (self->line_observer_) self->line_observer_(*line);
                self->emit_monitor(0, /*tx=*/false, *line);  // FLARM RX → monitor
                // Record FLARM-source GPS liveness BEFORE the forward gate
                // — we want the dedup in forward_to_instr to know FLARM is
                // alive even when the port's pass mask has no GPS classes
                // and FLARM's GGA/RMC isn't actually reaching
                // UART2. Otherwise a no-UART2-GPS config would still allow
                // client GPS through, defeating the point.
                if (line->size() >= 6 && (*line)[0] == '$') {
                    const auto kind = classify_echoable(*line);
                    const std::int64_t now_us = esp_timer_get_time();
                    if (kind == EchoableKind::Gga)
                        self->last_flarm_gga_us_.store(now_us,
                            std::memory_order_relaxed);
                    else if (kind == EchoableKind::Rmc)
                        self->last_flarm_rmc_us_.store(now_us,
                            std::memory_order_relaxed);
                }
                // Instrument port (INSTR1) — apply the user-selected
                // forwarder mode. FLARM-origin lines bypass the GPS dedup
                // (they ARE the source we'd be deduping against).
                if (self->should_forward_to_instr(*line, /*from_external=*/false)) {
                    if (forward_line_to_uart(self->instr_, *line))
                        self->note_instr_tx(1, *line);  // INSTR1 echo + monitor TX
                }
                // V3 second instrument port (INSTR2) — its own filter,
                // independent of INSTR1's. V3β.2: note_instr_tx(2) marks the
                // INSTR2 echo slot (so instr2_rx_task drops the same-wire
                // loopback) and feeds the monitor's INSTR2 TX lane.
                if (self->instr2_bus_
                        && port_config::passes(self->instr2_pass_mask_, *line)) {
                    if (forward_line_to_uart(*self->instr2_bus_, *line))
                        self->note_instr_tx(2, *line);
                }
                if (self->flarm_sink_) self->flarm_sink_->push_line(*line);
            }
        }
        apply_baud(hunt.feed(esp_timer_get_time(), n, valid_now));
        if (int locked = 0; hunt.take_locked(locked)) {
            ESP_LOGW(TAG, "FLARM baud search: locked at %d", locked);
            if (self->baud_found_) self->baud_found_(locked);
        }
        if (xTaskGetTickCount() - last_report > pdMS_TO_TICKS(10000)) {
            ESP_LOGI(TAG, "flarm: %zu lines / %zu B / 10s (reader-drops=%zu, "
                          "instr-full-drops=%u/%u since boot)",
                     lines, bytes, reader.dropped_count(),
                     static_cast<unsigned>(self->instr_.tx_dropped()),
                     static_cast<unsigned>(self->instr2_bus_
                                               ? self->instr2_bus_->tx_dropped() : 0u));
            lines = 0;
            bytes = 0;
            last_report = xTaskGetTickCount();
        }
    }
    esp_task_wdt_delete(nullptr);
    self->flarm_rx_handle_ = nullptr;
    vTaskDelete(nullptr);
}

bool Router::try_match_pending(std::string_view line) {
    // Fast path: no waiter armed → no work. armed_ is only true while the
    // caller holds req_mutex_, which also guarantees pending_key_ / _result_
    // are valid to touch from this task (the caller will not unwind them
    // until armed_ goes back to false).
    if (!armed_.load(std::memory_order_acquire)) return false;

    const auto ack = nmea::parse_pflac_ack(line);
    if (ack.kind == nmea::PflacAck::Kind::NotAck) return false;
    // An error without a key (what a Classic FLARM sends) answers the one
    // request outstanding. Matching by key only made every refusal from a
    // Classic look like a timeout (ID DDDDDD, 2026-12-01).
    const bool keyless_error = ack.kind == nmea::PflacAck::Kind::Error && ack.key.empty();
    if (!keyless_error && ack.key != pending_key_) {
        // A $PFLAC,A,* for a different key — probably a late response from
        // a prior timed-out request, or user-triggered on the FLARM. Let
        // it fan out normally.
        return false;
    }

    // Multi-line mode: accumulate every matching line; don't complete.
    // The caller's own timer decides when to consume the buffer. We still
    // consume the line (return true) so it doesn't fan out to other
    // observers that would interpret it as a user-visible NMEA event.
    //
    // multi_guard_ coordinates with the caller's disarm → std::move read.
    // We re-check pending_multi_ under the guard so a caller that already
    // disarmed sees an empty write window even if it raced our first load.
    if (pending_multi_.load(std::memory_order_acquire)) {
        xSemaphoreTake(multi_guard_, portMAX_DELAY);
        if (pending_multi_.load(std::memory_order_acquire)) {
            if (ack.kind == nmea::PflacAck::Kind::Ok) {
                pending_multi_values_.emplace_back(ack.value);
            } else if (pending_result_.status != PflacResult::Status::Error) {
                pending_result_.status = PflacResult::Status::Error;
                pending_result_.error  = ack.value;
            }
        }
        xSemaphoreGive(multi_guard_);
        return true;
    }

    // Single-line mode: claim the completion. If the caller already claimed
    // done (its own timeout fired first and we're now racing its cleanup),
    // drop through so the line is not silently swallowed twice.
    bool expected = false;
    if (!pending_done_.compare_exchange_strong(expected, true,
                                               std::memory_order_acq_rel)) {
        return false;
    }

    if (ack.kind == nmea::PflacAck::Kind::Ok) {
        pending_result_.status = PflacResult::Status::Ok;
        pending_result_.value  = ack.value;
    } else {
        pending_result_.status = PflacResult::Status::Error;
        pending_result_.error  = ack.value;  // ERROR reason tail
    }
    xSemaphoreGive(req_sem_);
    return true;
}

PflacResult Router::send_and_wait_pflac(std::string_view key,
                                        std::string_view set_value,
                                        int timeout_ms) {
    PflacResult out{};

    // Interlock: if bincom is active, UART1 belongs to the SessionManager
    // and any NMEA we write would corrupt the binary stream. Fail fast so
    // the HTTP handler can return 409 Conflict.
    if (session_mgr_ && session_mgr_->session_in_progress()) {
        out.status = PflacResult::Status::Busy;
        return out;
    }

    // Serialise callers — exactly one waiter at a time. The arbitration
    // wait is capped at REQ_MUTEX_MAX_WAIT_MS independently of the
    // caller's timeout_ms so a long-running op in flight (CLEARMEM is
    // up to 30 s) returns fast-Busy here rather than letting HTTP
    // handlers stack up behind it.
    const int mutex_wait_ms = std::min(timeout_ms, REQ_MUTEX_MAX_WAIT_MS);
    if (xSemaphoreTake(req_mutex_, pdMS_TO_TICKS(mutex_wait_ms)) != pdTRUE) {
        out.status = PflacResult::Status::Busy;
        return out;
    }

    // Set up the router-owned pending slot. We own req_mutex_ until we
    // return, so the RX task's reads of these fields are well-defined.
    pending_key_    = upper_copy(key);
    pending_result_ = {};
    pending_done_.store(false, std::memory_order_release);
    // Drain any stale give from a previous run before arming.
    (void)xSemaphoreTake(req_sem_, 0);
    armed_.store(true, std::memory_order_release);

    // Build the request line: $PFLAC,R,KEY  or  $PFLAC,S,KEY,VALUE — same
    // shape as flarm_session::send_nmea().
    char body[288];
    int  body_len = 0;
    if (set_value.empty()) {
        body_len = std::snprintf(body, sizeof(body), "PFLAC,R,%.*s",
                                 static_cast<int>(key.size()), key.data());
    } else {
        body_len = std::snprintf(body, sizeof(body), "PFLAC,S,%.*s,%.*s",
                                 static_cast<int>(key.size()), key.data(),
                                 static_cast<int>(set_value.size()), set_value.data());
    }
    bool tx_ok = false;
    if (body_len > 0 && static_cast<std::size_t>(body_len) < sizeof(body) - 8) {
        const std::uint8_t cs = nmea::checksum(std::string_view(body, body_len));
        char line[296];
        const int line_len = std::snprintf(line, sizeof(line), "$%s*%02X\r\n", body, cs);
        if (line_len > 0 && static_cast<std::size_t>(line_len) < sizeof(line)) {
            xSemaphoreTake(tx_mutex_, portMAX_DELAY);
            tx_ok = flarm_.write(std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t*>(line),
                static_cast<std::size_t>(line_len)));
            xSemaphoreGive(tx_mutex_);
            if (tx_ok) emit_monitor(0, /*tx=*/true,
                std::string_view(line, static_cast<std::size_t>(line_len)));
        }
    }

    if (!tx_ok) {
        ESP_LOGW(TAG, "PFLAC TX failed for key=%.*s",
                 static_cast<int>(key.size()), key.data());
    } else {
        // Wait for the RX task to fill the slot, or time out.
        (void)xSemaphoreTake(req_sem_, pdMS_TO_TICKS(timeout_ms));
    }

    // Claim the completion: whoever flips pending_done_ first owns the
    // result. If the RX task won, we read its result; otherwise it's a
    // timeout (or the TX failed).
    bool expected = false;
    if (pending_done_.compare_exchange_strong(expected, true,
                                              std::memory_order_acq_rel)) {
        out.status = PflacResult::Status::Timeout;
    } else {
        out = pending_result_;
    }

    // Disarm AFTER reading pending_result_ so the RX task can't race us
    // by touching the slot mid-read. Between the CAS above and this
    // store, any RX-task match attempt will fail its own CAS and bail.
    armed_.store(false, std::memory_order_release);
    xSemaphoreGive(req_mutex_);
    return out;
}

PflacResultMulti Router::send_and_wait_pflac_multi(std::string_view key, int collect_ms) {
    PflacResultMulti out{};

    if (session_mgr_ && session_mgr_->session_in_progress()) {
        out.status = PflacResultMulti::Status::Busy;
        return out;
    }

    // Same arbitration cap as the single-line variant — see
    // REQ_MUTEX_MAX_WAIT_MS comment above. The actual collection window
    // (collect_ms) is unaffected once we hold the mutex.
    const int mutex_wait_ms = std::min(collect_ms, REQ_MUTEX_MAX_WAIT_MS);
    if (xSemaphoreTake(req_mutex_, pdMS_TO_TICKS(mutex_wait_ms)) != pdTRUE) {
        out.status = PflacResultMulti::Status::Busy;
        return out;
    }

    pending_key_    = upper_copy(key);
    pending_result_ = {};
    pending_multi_values_.clear();
    pending_done_.store(false, std::memory_order_release);
    pending_multi_.store(true, std::memory_order_release);
    armed_.store(true, std::memory_order_release);

    // Same PFLAC,R,KEY wire format as the single-line variant.
    char body[288];
    const int  body_len = std::snprintf(body, sizeof(body), "PFLAC,R,%.*s",
                                         static_cast<int>(key.size()), key.data());
    bool tx_ok = false;
    if (body_len > 0 && static_cast<std::size_t>(body_len) < sizeof(body) - 8) {
        const std::uint8_t cs = nmea::checksum(std::string_view(body, body_len));
        char line[296];
        const int line_len = std::snprintf(line, sizeof(line), "$%s*%02X\r\n", body, cs);
        if (line_len > 0 && static_cast<std::size_t>(line_len) < sizeof(line)) {
            xSemaphoreTake(tx_mutex_, portMAX_DELAY);
            tx_ok = flarm_.write(std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t*>(line),
                static_cast<std::size_t>(line_len)));
            xSemaphoreGive(tx_mutex_);
            if (tx_ok) emit_monitor(0, /*tx=*/true,
                std::string_view(line, static_cast<std::size_t>(line_len)));
        }
    }

    if (!tx_ok) {
        ESP_LOGW(TAG, "PFLAC multi TX failed for key=%.*s",
                 static_cast<int>(key.size()), key.data());
    } else {
        // The multi path does NOT signal req_sem_ on each match — it just
        // keeps appending. We wait out the full window.
        vTaskDelay(pdMS_TO_TICKS(collect_ms));
    }

    // Disarm atomically w.r.t. the RX task's multi-match path. Holding
    // multi_guard_ while we clear pending_multi_ + move out the vector
    // guarantees the RX task can't sneak a post-disarm emplace_back in.
    armed_.store(false, std::memory_order_release);
    xSemaphoreTake(multi_guard_, portMAX_DELAY);
    pending_multi_.store(false, std::memory_order_release);
    out.values = std::move(pending_multi_values_);
    xSemaphoreGive(multi_guard_);
    if (!out.values.empty()) {
        out.status = PflacResultMulti::Status::Ok;
    } else if (pending_result_.status == PflacResult::Status::Error) {
        out.status = PflacResultMulti::Status::Error;
        out.error  = std::move(pending_result_.error);
    } else if (!tx_ok) {
        // We never got the PFLAC,R,KEY onto the wire — distinct from a
        // "no ack within the window" timeout because there's nothing to
        // wait for. Lets the caller surface "wire / UART problem" instead
        // of misattributing it to the FLARM.
        out.status = PflacResultMulti::Status::SendFailed;
    } else {
        // TX succeeded but no ack of any kind arrived within the window —
        // key might be unsupported on this device. Distinguish from Timeout
        // so the caller can surface the right message.
        out.status = PflacResultMulti::Status::Empty;
    }

    xSemaphoreGive(req_mutex_);
    return out;
}

void Router::forward_to_flarm(std::string_view line) {
    // Bincom interlock: if SessionManager owns UART1 right now, dropping a
    // few NMEA bytes silently is the right thing — the alternative is
    // corrupting an in-flight binary frame.
    if (session_mgr_ && session_mgr_->session_in_progress()) return;

    line = strip_crlf(line);
    if (line.empty() || line[0] != '$') return;

    char buf[288];
    const std::size_t n = std::min(line.size(), sizeof(buf) - 2);
    std::memcpy(buf, line.data(), n);
    buf[n]     = '\r';
    buf[n + 1] = '\n';

    if (g_uart1_byte_trace.load(std::memory_order_relaxed)) {
        ESP_LOGI(TAG, "TX UART1: %.*s",
                 static_cast<int>(n), buf);
    }
    xSemaphoreTake(tx_mutex_, portMAX_DELAY);
    flarm_.write(std::span<const std::uint8_t>(
        reinterpret_cast<const std::uint8_t*>(buf), n + 2));
    xSemaphoreGive(tx_mutex_);
    emit_monitor(0, /*tx=*/true, std::string_view(buf, n));  // FLARM TX → monitor
}

Router::InstrTxStats Router::instr_tx_stats(int port) const {
    const uart_bus::UartBus* bus = (port == 1) ? &instr_
                                 : (port == 2) ? instr2_bus_ : nullptr;
    if (!bus) return {};
    return {bus->tx_dropped(), bus->tx_last_drop_us()};
}

void Router::set_secondary_instr_sink(uart_bus::UartBus* bus,
                                      std::uint16_t pass_mask,
                                      tcp_nmea::LineSink* rx_sink) {
    instr2_bus_    = bus;
    instr2_pass_mask_ = pass_mask;
    instr2_sink_   = rx_sink;   // non-null → instr2_rx_task is started in start()
}

void Router::forward_to_instr(std::string_view line) {
    line = strip_crlf(line);
    if (line.empty() || line[0] != '$') return;

    // Apply the user-selected mode + FLARM-as-GPS-source dedup. Drops
    // here are silent — the line still reached us via TCP/BLE inbound
    // and was visible to any other observer; we just don't put it on
    // the UART2 wire.
    if (!should_forward_to_instr(line, /*from_external=*/true)) return;

    char buf[288];
    const std::size_t n = std::min(line.size(), sizeof(buf) - 2);
    std::memcpy(buf, line.data(), n);
    buf[n]     = '\r';
    buf[n + 1] = '\n';

    // No tx_mutex on UART2 — the underlying UartBus has its own internal
    // mutex (per app_main's "Direct access is fine" note), and there's no
    // bincom-style exclusive-mode protocol on the instrument port that we'd
    // need to serialise against. nav_emitter_task and the LX-port inbound
    // dispatcher both write to UART2 without coordinating, today.
    if (!instr_.write_line(std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(buf), n + 2),
            is_essential_for_instr(line))) {
        return;   // port full: dropped, so there is no echo to expect
    }

    // Notify the echo filter so the LX160's same-wire loopback of this line
    // is dropped instead of fanned back out to TCP/BLE/WS clients. Also feeds
    // the INSTR1 monitor TX lane.
    note_instr_tx(1, std::string_view(buf, n));
}

void Router::forward_to_instr2(std::string_view line) {
    if (!instr2_bus_) return;
    line = strip_crlf(line);
    if (line.empty() || line[0] != '$') return;
    // What an app sends in follows the port's filter, as on INSTR1. Until
    // 2026-11-23 any '$' line went straight to the wire here.
    if (!should_forward(instr2_pass_mask_, line, /*from_external=*/true)) return;

    char buf[288];
    const std::size_t n = std::min(line.size(), sizeof(buf) - 2);
    std::memcpy(buf, line.data(), n);
    buf[n]     = '\r';
    buf[n + 1] = '\n';

    // instr2_bus has its own internal write mutex (like instr_); no tx_mutex.
    if (!instr2_bus_->write_line(std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t*>(buf), n + 2),
            is_essential_for_instr(line))) {
        return;   // port full: dropped
    }

    // Mark the INSTR2 echo slot (drop the same-wire loopback) + monitor TX.
    note_instr_tx(2, std::string_view(buf, n));
}

void Router::mark_tx_echo(EchoSlot& gga, EchoSlot& rmc, EchoSlot& rmb,
                          std::string_view line) {
    line = strip_crlf(line);
    const auto kind = classify_echoable(line);
    if (kind == EchoableKind::None) return;

    EchoSlot* slot = (kind == EchoableKind::Gga) ? &gga
                   : (kind == EchoableKind::Rmc) ? &rmc
                   :                                &rmb;
    xSemaphoreTake(echo_mutex_, portMAX_DELAY);
    auto& e = slot->entries[slot->next];
    e.body.assign(line);
    e.when_us  = esp_timer_get_time();
    slot->next = (slot->next + 1) % EchoSlot::kDepth;
    xSemaphoreGive(echo_mutex_);
}

bool Router::match_echo(const EchoSlot& gga, const EchoSlot& rmc,
                        const EchoSlot& rmb, std::string_view rx_line) {
    rx_line = strip_crlf(rx_line);
    const auto kind = classify_echoable(rx_line);
    if (kind == EchoableKind::None) return false;

    const EchoSlot* slot = (kind == EchoableKind::Gga) ? &gga
                         : (kind == EchoableKind::Rmc) ? &rmc
                         :                                &rmb;
    bool match = false;
    const std::int64_t now_us = esp_timer_get_time();
    xSemaphoreTake(echo_mutex_, portMAX_DELAY);
    for (const auto& e : slot->entries) {
        if (e.when_us > 0 && (now_us - e.when_us) < ECHO_WINDOW_US && e.body == rx_line) {
            match = true;
            break;
        }
    }
    xSemaphoreGive(echo_mutex_);
    return match;
}

void Router::mark_instr_tx(std::string_view line) {
    mark_tx_echo(echo_gga_, echo_rmc_, echo_rmb_, line);
}
void Router::mark_instr2_tx(std::string_view line) {
    mark_tx_echo(echo2_gga_, echo2_rmc_, echo2_rmb_, line);
}
bool Router::is_recent_echo(std::string_view rx_line) {
    return match_echo(echo_gga_, echo_rmc_, echo_rmb_, rx_line);
}
bool Router::is_recent_echo2(std::string_view rx_line) {
    return match_echo(echo2_gga_, echo2_rmc_, echo2_rmb_, rx_line);
}

void Router::set_nmea_monitor(NmeaMonitor cb) {
    monitor_observer_ = std::move(cb);
}

void Router::emit_monitor(std::uint8_t port, bool tx, std::string_view line) {
    if (!monitor_observer_) return;
    line = strip_crlf(line);
    if (line.empty()) return;
    monitor_observer_(port, tx, line);
}

void Router::note_instr_tx(std::uint8_t port, std::string_view line) {
    if (port == 1)      mark_instr_tx(line);
    else if (port == 2) mark_instr2_tx(line);
    emit_monitor(port, /*tx=*/true, line);
}

std::int64_t Router::last_instr_rx_us(std::uint8_t port) const noexcept {
    if (port == 1) return last_instr1_rx_us_.load(std::memory_order_relaxed);
    if (port == 2) return last_instr2_rx_us_.load(std::memory_order_relaxed);
    return 0;
}

bool Router::should_forward_to_instr(std::string_view line,
                                     bool from_external) const noexcept {
    return should_forward(instr_pass_mask_, line, from_external);
}

bool Router::should_forward(std::uint16_t mask, std::string_view line,
                            bool from_external) const noexcept {
    if (!port_config::passes(mask, line)) return false;

    // FLARM-as-GPS-source dedup: client-origin GGA/RMC are dropped while
    // FLARM's own GGA/RMC are arriving fresh. Promotes the client to
    // fallback once FLARM goes silent (≥ kFlarmGpsFreshUs). $GPRMB is
    // arbiter-deduped upstream and never reaches forward_to_instr today
    // — but if it ever does, we don't gate it here.
    if (from_external) {
        const auto kind = classify_echoable(line);
        const std::int64_t now_us = esp_timer_get_time();
        if (kind == EchoableKind::Gga) {
            const std::int64_t last =
                last_flarm_gga_us_.load(std::memory_order_relaxed);
            if (last > 0 && (now_us - last) < kFlarmGpsFreshUs) return false;
        } else if (kind == EchoableKind::Rmc) {
            const std::int64_t last =
                last_flarm_rmc_us_.load(std::memory_order_relaxed);
            if (last > 0 && (now_us - last) < kFlarmGpsFreshUs) return false;
        }
    }
    return true;
}

void Router::instr_rx_task(void* arg) {
    auto* self = static_cast<Router*>(arg);
    nmea::LineReader reader;
    std::uint8_t buf[128];
    std::size_t bytes        = 0;
    std::size_t lines        = 0;
    std::size_t echoes       = 0;
    std::size_t lxwp_lines   = 0;
    std::size_t other_lines  = 0;
    TickType_t  last_report  = xTaskGetTickCount();

    esp_task_wdt_add(nullptr);
    while (self->running_.load()) {
        esp_task_wdt_reset();
        const std::size_t n = self->instr_.read(buf, sizeof(buf), READ_TIMEOUT_MS);
        if (n > 0) {
            self->last_instr1_rx_us_.store(esp_timer_get_time(),
                                           std::memory_order_relaxed);
            bytes += n;
            reader.push(std::span<const std::uint8_t>(buf, n));
            while (auto line = reader.pop_line()) {
                ++lines;
                // LX160 (and any RS232 instrument that loops the same wire)
                // mirrors our position fix back. Drop the echo before fan-out
                // so TCP/BLE/WS clients don't see GPGGA/RMC/RMB twice.
                if (self->is_recent_echo(*line)) {
                    ++echoes;
                    continue;
                }
                self->emit_monitor(1, /*tx=*/false, *line);  // INSTR1 RX → monitor
                if (line->starts_with("$LXWP")) {
                    ++lxwp_lines;
                } else {
                    ++other_lines;
                }
                // Fan out instrument-emitted sentences to lx_sink_ (TCP :4000)
                // and, when the pilot has opted in via the ble.include_lx
                // portal toggle, to the BLE peripheral too. The original 2026-
                // 04-26 design kept BLE FLARM-only because synchronous notifies
                // back-pressured the RX task into stalling TCP; the BLE tx
                // queue (added 2026-04-27) drops on overflow instead, so a
                // slow BLE link no longer affects this path.
                // Deliberately NOT writing to UART1 — the instrument has no
                // business injecting NMEA into the FLARM data port.
                if (self->lx_sink_) self->lx_sink_->push_line(*line);
                if (self->lx_line_observer_) self->lx_line_observer_(*line);
            }
        }
        if (xTaskGetTickCount() - last_report > pdMS_TO_TICKS(10000)) {
            ESP_LOGI(TAG, "instr: %zu B / %zu lines / 10s "
                     "(echoes=%zu, lxwp=%zu, other=%zu, reader-drops=%zu)",
                     bytes, lines, echoes, lxwp_lines, other_lines,
                     reader.dropped_count());
            bytes = 0; lines = 0; echoes = 0; lxwp_lines = 0; other_lines = 0;
            last_report = xTaskGetTickCount();
        }
    }
    esp_task_wdt_delete(nullptr);
    self->instr_rx_handle_ = nullptr;
    vTaskDelete(nullptr);
}

// V3β.2: INSTR2 (P3 / UART2) RX surfacing. Mirrors instr_rx_task but reads the
// secondary instrument bus, uses INSTR2's own echo slots, and fans surviving
// lines only to instr2_sink_ (TCP :8881) + the monitor — never to BLE or the
// FLARM port. Started by start() only when instr2_bus_ && instr2_sink_ are set.
void Router::instr2_rx_task(void* arg) {
    auto* self = static_cast<Router*>(arg);
    nmea::LineReader reader;
    std::uint8_t buf[128];
    std::size_t bytes       = 0;
    std::size_t lines       = 0;
    std::size_t echoes      = 0;
    std::size_t fanned      = 0;
    TickType_t  last_report = xTaskGetTickCount();

    esp_task_wdt_add(nullptr);
    while (self->running_.load()) {
        esp_task_wdt_reset();
        const std::size_t n =
            self->instr2_bus_->read(buf, sizeof(buf), READ_TIMEOUT_MS);
        if (n > 0) {
            self->last_instr2_rx_us_.store(esp_timer_get_time(),
                                           std::memory_order_relaxed);
            bytes += n;
            reader.push(std::span<const std::uint8_t>(buf, n));
            while (auto line = reader.pop_line()) {
                ++lines;
                // Drop the instrument's same-wire loopback of the FLARM/nav
                // stream we fanned to INSTR2 (its own echo slots).
                if (self->is_recent_echo2(*line)) {
                    ++echoes;
                    continue;
                }
                self->emit_monitor(2, /*tx=*/false, *line);  // INSTR2 RX → monitor
                if (self->instr2_sink_) self->instr2_sink_->push_line(*line);
                ++fanned;
            }
        }
        if (xTaskGetTickCount() - last_report > pdMS_TO_TICKS(10000)) {
            ESP_LOGI(TAG, "instr2: %zu B / %zu lines / 10s "
                     "(echoes=%zu, fanned=%zu, reader-drops=%zu)",
                     bytes, lines, echoes, fanned, reader.dropped_count());
            bytes = 0; lines = 0; echoes = 0; fanned = 0;
            last_report = xTaskGetTickCount();
        }
    }
    esp_task_wdt_delete(nullptr);
    self->instr2_rx_handle_ = nullptr;
    vTaskDelete(nullptr);
}

}  // namespace router
