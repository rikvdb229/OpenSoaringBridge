#include "http_api/server.hpp"

#include "internal.hpp"

#include <atomic>
#include <cstdio>

#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "flarm_session/coord.hpp"
#include "session_manager/manager.hpp"

namespace http_api {

using namespace http_api::detail;

// POST /api/session/close — explicit close of a held bincom session. Returns
// 200 regardless of whether a session was actually held; this is
// idempotent. Used by the portal's "Close session" button and the
// pagehide sendBeacon fallback.
esp_err_t HttpApi::session_close_handler(httpd_req_t* req) {
    auto* self = api_from(req);
    if (!self->may_close_session(req)) {
        ESP_LOGI("http_api", "session close from a page that does not own it: ignored");
        httpd_resp_set_type(req, CT_JSON);
        return httpd_resp_sendstr(req, R"({"ok":true,"closed":false,"reason":"not_owner"})");
    }
    // close() sends MSG_EXIT and then waits for NMEA, which on a Classic FLARM
    // is its whole reboot (32–60 s on the bench). Doing that here froze httpd
    // for every close: the leave-Flights timer, pagehide and the button
    // (bench 2026-11-11: "I cannot access the bridge anymore"). Answer now,
    // close on a short-lived task. One closer at a time; a second request
    // while one runs has nothing left to do.
    static std::atomic<bool> closing{false};
    bool expected = false;
    if (closing.compare_exchange_strong(expected, true)) {
        auto closer = [](void* arg) {
            static_cast<HttpApi*>(arg)->mgr_.close();
            closing.store(false);
            vTaskDelete(nullptr);
        };
        if (xTaskCreate(closer, "sess_close", 4096, self, 4, nullptr) != pdPASS) {
            closing.store(false);
            return send_json_error(req, "503 Service Unavailable", "no memory for close task");
        }
    }
    httpd_resp_set_type(req, CT_JSON);
    return httpd_resp_sendstr(req, R"({"ok":true,"closed":true})");
}

void HttpApi::claim_session(httpd_req_t* req) {
    std::string page = query_value(req, "page", 24);
    std::lock_guard<std::mutex> lk(owner_mu_);
    session_owner_ = std::move(page);
}

bool HttpApi::may_close_session(httpd_req_t* req) {
    const std::string page = query_value(req, "page", 24);
    if (page.empty()) return true;  // explicit "Close session" button
    std::lock_guard<std::mutex> lk(owner_mu_);
    return session_owner_.empty() || session_owner_ == page;
}

// POST /api/recover[?aggressive=1]
// Default mode: force-close any held bincom session, then do one full
// bincom enter+exit cycle. Matches the old behaviour.
// Aggressive mode: same but repeats up to 3 times with a 2 s gap between
// rounds. Useful when the FLARM's bincom parser is confused and doesn't
// respond to the first MSG_EXIT (rare but we've seen it on bench when
// MSG_EXIT lands mid-reboot).
esp_err_t HttpApi::recover_handler(httpd_req_t* req) {
    // Intentionally NOT gated by send_503_if_flarm_offline(): "FLARM offline"
    // per classify_link() means 3 s of UART1 silence, which is the *exact*
    // state a wedged-in-bincom FLARM presents (bincom emits no NMEA). Gating
    // recovery on "device responding" makes recovery only work when you
    // don't need it. MSG_EXIT is safe to send into a silent UART1 — at worst
    // it's wasted bytes; at best it un-wedges the device.
    auto* self = api_from(req);

    // Single-flight guard: each call holds UART1 for up to 120 s (aggressive:
    // 360 s). A misbehaving client hammering the endpoint would queue tasks
    // and hold bincom for minutes, blocking flight downloads. Reject overlap
    // with 429 instead of stacking.
    static std::atomic<bool> recover_in_flight{false};
    bool expected = false;
    if (!recover_in_flight.compare_exchange_strong(expected, true)) {
        return send_json_error(req, "429 Too Many Requests",
                               "recover already running");
    }

    bool aggressive = false;
    const size_t qlen = httpd_req_get_url_query_len(req) + 1;
    if (qlen > 1 && qlen < 128) {
        char qbuf[128];
        if (httpd_req_get_url_query_str(req, qbuf, qlen) == ESP_OK) {
            char val[8];
            if (httpd_query_key_value(qbuf, "aggressive", val, sizeof(val)) == ESP_OK
                && (val[0] == '1' || val[0] == 't' || val[0] == 'T')) {
                aggressive = true;
            }
        }
    }

    // Each round does MSG_EXIT + up to 120 s wait for NMEA — aggressive mode
    // does three. Definitely not something to sit on the httpd worker for.
    const esp_err_t r = dispatch_async(req, "rec_wrk", 4096, /*prio=*/4,
        [self, aggressive](httpd_req_t* areq) {
            self->mgr_.close();
            const int rounds = aggressive ? 3 : 1;
            bool recovered = false;
            int  round_used = 0;
            for (int i = 0; i < rounds && !recovered; ++i) {
                round_used = i + 1;
                const bool ok = self->mgr_.run(
                    [](flarm_session::FlarmDevice& dev) {
                        (void)dev.enter_binary_mode();
                        return true;
                    },
                    /*hold_ms=*/0, /*recovery=*/true);
                if (ok) recovered = true;
                else if (aggressive) vTaskDelay(pdMS_TO_TICKS(2000));
            }

            httpd_resp_set_type(areq, CT_JSON);
            char body[128];
            std::snprintf(body, sizeof(body),
                          R"({"ok":%s,"aggressive":%s,"rounds":%d,"outage_s":%d})",
                          recovered ? "true" : "false",
                          aggressive ? "true" : "false",
                          round_used,
                          aggressive ? 120 * rounds : 120);
            httpd_resp_sendstr(areq, body);
            recover_in_flight.store(false);
        });
    // dispatch_async returning non-OK means it already sent the error
    // response and the worker callback never ran — release the gate so a
    // future call isn't permanently locked out.
    if (r != ESP_OK) recover_in_flight.store(false);
    return r;
}

}  // namespace http_api
