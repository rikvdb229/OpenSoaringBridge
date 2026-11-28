#include "router/boot_recovery.hpp"

#include <cstdint>
#include <memory>
#include <utility>

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "bincom/constants.hpp"
#include "flarm_session/session.hpp"
#include "nmea/line_reader.hpp"
#include "uart_bus/esp_transport.hpp"

namespace router {

namespace {

constexpr char TAG[] = "boot_recov";

bool see_any_nmea(uart_bus::UartBus& bus, nmea::LineReader& reader, int budget_ms) {
    const TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(budget_ms);
    std::uint8_t buf[64];
    while (xTaskGetTickCount() < deadline) {
        const std::size_t n = bus.read(buf, sizeof(buf), 100);
        if (n > 0) {
            reader.push(std::span<const std::uint8_t>(buf, n));
            if (reader.pop_line()) return true;
        }
    }
    return false;
}

}  // namespace

namespace {

struct BootRecoveryCtx {
    session_manager::SessionManager* mgr;
    std::function<bool()>            nmea_seen;
    int                              listen_ms;
};

void boot_recovery_task(void* arg) {
    // Own the context for the task lifetime; free on exit.
    std::unique_ptr<BootRecoveryCtx> ctx{static_cast<BootRecoveryCtx*>(arg)};

    // Give the rest of app_main a beat to wire up its observers, then poll
    // every 100 ms up to listen_ms looking for NMEA activity via the caller-
    // supplied predicate. The router (already running) is the actual consumer
    // of the UART — we just read its output signal.
    vTaskDelay(pdMS_TO_TICKS(200));
    const TickType_t deadline = xTaskGetTickCount() + pdMS_TO_TICKS(ctx->listen_ms);
    while (xTaskGetTickCount() < deadline) {
        if (ctx->nmea_seen && ctx->nmea_seen()) {
            ESP_LOGI(TAG, "FLARM is in NMEA mode (router saw traffic) — no recovery needed");
            vTaskDelete(nullptr);
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    // No NMEA yet — assume either FLARM wedged in bincom from a prior session,
    // or nothing physically connected. Either way: one MSG_EXIT attempt is
    // the right thing to do. SessionManager::run() handles the UART yield and,
    // on scope exit, sends MSG_EXIT and waits for NMEA to resume — all in the
    // background, not blocking anyone.
    //
    // The session only sends MSG_EXIT when it knows the FLARM is in binary
    // mode, which it learns from a ping in enter_binary_mode(). Until
    // 2026-11-23 this callback was empty, so no ping was sent, the session
    // believed there was nothing to exit, and the FLARM stayed silent: bench,
    // a Classic left in binary mode by a bridge restart got 0 bytes from this
    // recovery in 120 s. Same call as the portal's "Restart the FLARM".
    ESP_LOGW(TAG, "No NMEA after %d ms — attempting bincom recovery via SessionManager",
             ctx->listen_ms);
    const bool ok = ctx->mgr->run(
        [](flarm_session::FlarmDevice& dev) {
            const bool in_binary = dev.enter_binary_mode();
            ESP_LOGW(TAG, "FLARM %s — %s",
                     in_binary ? "answers a binary ping" : "does not answer a binary ping",
                     in_binary ? "sending EXIT" : "nothing connected, or it is starting up");
            return true;
        },
        /*hold_ms=*/0, /*recovery=*/true);
    if (ok) {
        ESP_LOGI(TAG, "recovery session completed");
    } else {
        ESP_LOGW(TAG, "recovery session rejected (another session was running)");
    }
    vTaskDelete(nullptr);
}

}  // namespace

void start_boot_recovery_task(session_manager::SessionManager& mgr,
                              std::function<bool()>            nmea_seen,
                              int                              listen_ms) {
    auto* ctx       = new BootRecoveryCtx{};
    ctx->mgr        = &mgr;
    ctx->nmea_seen  = std::move(nmea_seen);
    ctx->listen_ms  = listen_ms;
    xTaskCreate(&boot_recovery_task, "boot_recov", 4096, ctx,
                /*prio=*/4, nullptr);
}

bool recover_if_needed(uart_bus::UartBus& flarm, int listen_ms, int recover_ms) {
    nmea::LineReader reader;
    ESP_LOGI(TAG, "Listening %d ms for FLARM NMEA on UART%d...",
             listen_ms, static_cast<int>(flarm.port()));
    if (see_any_nmea(flarm, reader, listen_ms)) {
        ESP_LOGI(TAG, "FLARM is in NMEA mode — skipping recovery");
        return true;
    }

    ESP_LOGW(TAG, "No NMEA in %d ms — assuming FLARM wedged in bincom; sending MSG_EXIT",
             listen_ms);

    uart_bus::EspUartTransport transport(flarm);
    std::uint16_t seq = 0;
    flarm_session::send_frame(transport, seq, bincom::MSG_EXIT);

    // Budget per stress.py: FLARM boots in 25-40 s.
    ESP_LOGI(TAG, "Waiting up to %d ms for FLARM NMEA to resume...", recover_ms);
    const bool resumed = see_any_nmea(flarm, reader, recover_ms);
    if (resumed) {
        ESP_LOGI(TAG, "FLARM NMEA resumed — boot recovery succeeded");
    } else {
        ESP_LOGE(TAG, "FLARM still silent after %d ms — starting routing anyway", recover_ms);
    }
    return resumed;
}

}  // namespace router
