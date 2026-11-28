#include "session_manager/manager.hpp"

#include <cstdint>

#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "nmea/line_reader.hpp"

namespace session_manager {

namespace {

constexpr char TAG[] = "session_mgr";

// After MSG_EXIT the FLARM reboots on Classic family. Bench 2026-11-11: one
// unit was back after 32 s, another needed 51–60 s (its bincom ACK and boot
// banner came at once, NMEA only after ~55 s), so the old 50 s ceiling gave
// up just before NMEA resumed (finding 2). The wait ends at the first valid
// line, so a generous ceiling costs a fast FLARM nothing. PowerFLARM family
// resumes NMEA sub-second; the app injects a RecoverMsFn returning ~3 s once
// hw_major >= 4 is observed via $PFLAV. If no policy is set (tests, boot), we
// fall back to the Classic-safe upper bound.
constexpr int RECOVER_MS_DEFAULT = 120000;

// Listens on UART1 for up to budget_ms looking for one valid NMEA sentence.
// Returns true once a checksum-valid line is seen.
//
// Diagnostics (bench 2026-11-10, open finding 2): a Classic FLARM timed out
// the full 50 s, yet the router read 41 valid lines the moment it got UART1
// back. Log what this loop actually saw, so the next occurrence shows whether
// no bytes arrived, bytes arrived but formed no valid line (baud or framing),
// or the first line simply came late.
bool wait_for_nmea(uart_bus::UartBus& uart, int budget_ms) {
    nmea::LineReader reader;
    std::uint8_t buf[64];
    std::size_t total = 0;
    std::uint8_t first[16] = {};
    std::size_t first_n = 0;
    std::int64_t first_byte_ms = -1;
    const std::int64_t t0 = esp_timer_get_time();
    const TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(budget_ms);
    while (xTaskGetTickCount() < deadline) {
        const std::size_t n = uart.read(buf, sizeof(buf), 200);
        if (n > 0) {
            if (first_byte_ms < 0) first_byte_ms = (esp_timer_get_time() - t0) / 1000;
            for (std::size_t i = 0; i < n && first_n < sizeof(first); ++i) first[first_n++] = buf[i];
            total += n;
            reader.push(std::span<const std::uint8_t>(buf, n));
            if (reader.pop_line()) {
                ESP_LOGI(TAG, "first NMEA line %lld ms after EXIT (%u bytes read)",
                         static_cast<long long>((esp_timer_get_time() - t0) / 1000),
                         static_cast<unsigned>(total));
                return true;
            }
        }
    }
    ESP_LOGW(TAG, "no valid NMEA line in %d ms: %u bytes read, first byte at %lld ms",
             budget_ms, static_cast<unsigned>(total), static_cast<long long>(first_byte_ms));
    if (first_n > 0) ESP_LOG_BUFFER_HEX_LEVEL(TAG, first, first_n, ESP_LOG_WARN);
    return false;
}

}  // namespace

SessionManager::SessionManager(uart_bus::UartBus& flarm)
    : uart_(flarm), transport_(flarm) {
    run_mutex_   = xSemaphoreCreateMutex();
    yielded_sem_ = xSemaphoreCreateBinary();
    resume_sem_  = xSemaphoreCreateBinary();
    configASSERT(run_mutex_ && yielded_sem_ && resume_sem_);
}

SessionManager::~SessionManager() {
    if (watchdog_handle_) {
        watchdog_stop_.store(true, std::memory_order_release);
        // Watchdog task polls every 500 ms; give it time to exit cleanly.
        for (int i = 0; i < 20 && watchdog_handle_ != nullptr; ++i) {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
    if (run_mutex_)   vSemaphoreDelete(run_mutex_);
    if (yielded_sem_) vSemaphoreDelete(yielded_sem_);
    if (resume_sem_)  vSemaphoreDelete(resume_sem_);
}

void SessionManager::yield_if_requested() {
    if (!requested_.load(std::memory_order_acquire)) return;

    // Signal the session task we've released the UART, then block until
    // the session is done. We hold no other locks here — this is the
    // router task's read loop.
    xSemaphoreGive(yielded_sem_);
    xSemaphoreTake(resume_sem_, portMAX_DELAY);
}

bool SessionManager::run(Callback cb, int hold_ms, bool recovery) {
    // Serialise concurrent sessions. Use a short timeout so a stuck
    // session doesn't hang an HTTP handler forever — callers treat a
    // failed take as "busy, try again".
    if (xSemaphoreTake(run_mutex_, pdMS_TO_TICKS(100)) != pdTRUE) {
        ESP_LOGW(TAG, "session already running — rejecting new request");
        return false;
    }

    // If no session is currently held, do the full UART-yield handshake.
    // Otherwise we already own UART1 and the router is parked.
    if (!held_) {
        ESP_LOGI(TAG, "requesting UART1 yield%s", recovery ? " (recovery)" : "");
        // Set before requested_, so no reader sees a download session first.
        recovering_.store(recovery, std::memory_order_release);
        requested_.store(true, std::memory_order_release);

        // Wait for the router to confirm it has yielded. If the router isn't
        // running (e.g. tests), we'd deadlock here — bound it at 2 s and
        // proceed anyway; the worst case is some router-driven traffic mixing
        // in, which the bincom parser will reject.
        if (xSemaphoreTake(yielded_sem_, pdMS_TO_TICKS(2000)) != pdTRUE) {
            ESP_LOGW(TAG, "router did not yield within 2s — proceeding anyway");
        }

        // Drain any bytes the router left mid-read.
        uart_.flush_rx();

        held_dev_.emplace(transport_);
        held_ = true;

        // Lazy-start the watchdog on first held session.
        if (watchdog_handle_ == nullptr) {
            xTaskCreate(&SessionManager::watchdog_task, "sess_wd", 2560, this,
                        /*prio=*/3, &watchdog_handle_);
        }
    } else {
        ESP_LOGD(TAG, "reusing held bincom session");
    }

    // Note: C++ exceptions are disabled in ESP-IDF (-fno-exceptions). The
    // callback must signal errors through its return value, not throw.
    const bool result = cb(*held_dev_);

    if (hold_ms > 0 && result) {
        // Extend the hold window. Watchdog task polls held_deadline_us_.
        held_deadline_us_.store(esp_timer_get_time() +
                                    static_cast<std::int64_t>(hold_ms) * 1000,
                                std::memory_order_release);
        xSemaphoreGive(run_mutex_);
        return result;
    }

    // One-shot mode OR callback failed: close now.
    close_held_locked();
    xSemaphoreGive(run_mutex_);
    return result;
}

void SessionManager::close() {
    xSemaphoreTake(run_mutex_, portMAX_DELAY);
    close_held_locked();
    xSemaphoreGive(run_mutex_);
}

void SessionManager::close_held_locked() {
    if (!held_) return;

    held_dev_->exit_binary_mode();

    int recover_ms = RECOVER_MS_DEFAULT;
    if (recover_ms_fn_) {
        const int policy = recover_ms_fn_();
        if (policy > 0) recover_ms = policy;
    }
    if (!wait_for_nmea(uart_, recover_ms)) {
        ESP_LOGW(TAG, "FLARM NMEA did not resume within %d ms after EXIT", recover_ms);
    } else {
        ESP_LOGI(TAG, "FLARM NMEA resumed — releasing UART");
    }

    held_dev_.reset();
    held_ = false;
    held_deadline_us_.store(0, std::memory_order_release);
    requested_.store(false, std::memory_order_release);
    recovering_.store(false, std::memory_order_release);
    xSemaphoreGive(resume_sem_);
}

void SessionManager::watchdog_task(void* arg) {
    auto* self = static_cast<SessionManager*>(arg);
    while (!self->watchdog_stop_.load(std::memory_order_acquire)) {
        vTaskDelay(pdMS_TO_TICKS(500));
        if (!self->held_) continue;
        const std::int64_t now = esp_timer_get_time();
        if (now < self->held_deadline_us_.load(std::memory_order_acquire)) continue;

        // Possibly time to close. Re-check under the run mutex to avoid
        // racing a concurrent run() that would extend the deadline.
        xSemaphoreTake(self->run_mutex_, portMAX_DELAY);
        if (self->held_ && esp_timer_get_time() >=
                self->held_deadline_us_.load(std::memory_order_acquire)) {
            ESP_LOGI(TAG, "held session idle — closing");
            self->close_held_locked();
        }
        xSemaphoreGive(self->run_mutex_);
    }
    self->watchdog_handle_ = nullptr;
    vTaskDelete(nullptr);
}

}  // namespace session_manager
