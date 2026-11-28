#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include "flarm_session/session.hpp"
#include "uart_bus/bus.hpp"
#include "uart_bus/esp_transport.hpp"

namespace session_manager {

// SessionManager coordinates on-demand bincom sessions with the normal
// NMEA passthrough router. It implements the yield protocol described in
// the plan: the router's flarm_rx task calls yield_if_requested() on each
// read iteration; when a session is pending, it yields UART1 until the
// session finishes.
//
// Usage (caller — typically an HTTP handler or console command):
//
//   session_manager::SessionManager& mgr = ...;
//   bool ok = mgr.run([](flarm_session::FlarmDevice& dev) {
//       if (!dev.enter_binary_mode()) return false;
//       auto flights = dev.list_flights();
//       // ... handle flights ...
//       return true;
//       // exit_binary_mode() is called for you on scope exit.
//   });
//
// Only one session runs at a time; concurrent calls to run() serialise.
// The router's flarm_rx task is suspended from its own side (no UART read
// happens while the session holds the bus) — no mutex is held across a
// blocking UART read, which avoids priority inversion.
class SessionManager {
public:
    explicit SessionManager(uart_bus::UartBus& flarm);
    ~SessionManager();

    SessionManager(const SessionManager&)            = delete;
    SessionManager& operator=(const SessionManager&) = delete;

    // Called from the router's flarm_rx task. Cheap no-op when no session
    // is pending. When a session is pending, signals the session task,
    // then blocks until the session releases the UART.
    void yield_if_requested();

    // Run an on-demand bincom session. Blocks until the callback returns.
    //
    // `hold_ms`:
    //   0 (default)     — one-shot. On return, MSG_EXIT is sent and we wait
    //                      for NMEA to resume before releasing the UART.
    //                      Preserves the historical behaviour.
    //   > 0             — keep the bincom session open for `hold_ms` past the
    //                      callback's return. Subsequent `run()` calls within
    //                      that window reuse the same FlarmDevice + UART lock
    //                      (no per-call MSG_EXIT + reboot). Each call extends
    //                      the window. A watchdog task closes the session
    //                      once the window lapses. Matches how XCSoar keeps
    //                      one bincom session across list + download(s).
    //
    // The FlarmDevice handed to the callback keeps its in_binary_mode_ flag
    // across calls within the held window, so `dev.enter_binary_mode()` is
    // idempotent — callbacks can (and should) call it unconditionally.
    using Callback = std::function<bool(flarm_session::FlarmDevice&)>;
    //
    // `recovery`: the caller is not using the FLARM, it is only sending
    // MSG_EXIT to a FLARM that may be stuck in binary mode (boot recovery,
    // "Restart the FLARM"). The UART is held exactly the same, but
    // download_session_active() stays false, so the portal does not announce
    // a download session while the bridge is only waiting for a FLARM.
    // Ignored when a session is already held.
    bool run(Callback cb, int hold_ms = 0, bool recovery = false);

    // Force-close any currently-held session immediately. Blocks until
    // MSG_EXIT + NMEA resume finish. No-op if no session is held.
    void close();

    // True whenever the manager holds UART1: a download session, its close
    // (MSG_EXIT + wait for NMEA) and a recovery. Use this to decide whether
    // UART1 may be used.
    bool session_in_progress() const { return requested_.load(); }

    // True for a real bincom session only, not for a recovery. Use this for
    // what the user is told (the status link, the portal's session banner).
    // Bench 2026-11-20: with no FLARM attached, boot recovery made the portal
    // show "FLARM download session open" for the first three minutes.
    bool download_session_active() const {
        return requested_.load() && !recovering_.load();
    }

    // Configure the post-MSG_EXIT NMEA-resume wait budget. The callback is
    // queried after every session release — so the policy tracks whatever
    // device is *currently* attached (a Classic→PowerFLARM hot-swap is
    // picked up automatically without a reboot, as long as the closure
    // reads live state rather than capturing it at install time).
    // Returning 0 (or leaving the policy unset) keeps the Classic-safe
    // default of 50000 ms. App wiring should return ~3000 ms once it
    // detects a PowerFLARM (hw_major >= 4), which recovers to NMEA
    // sub-second instead of 35-50 s.
    using RecoverMsFn = std::function<int()>;
    void set_recover_ms_fn(RecoverMsFn fn) { recover_ms_fn_ = std::move(fn); }

private:
    // Must hold run_mutex_. Sends MSG_EXIT, waits for NMEA to resume,
    // releases the UART back to the router. Idempotent: no-op if no
    // session is currently held.
    void close_held_locked();

    // Background task that polls held_deadline_us_ and closes the session
    // once idle time expires.
    static void watchdog_task(void* arg);

    uart_bus::UartBus&            uart_;
    uart_bus::EspUartTransport    transport_;
    SemaphoreHandle_t             run_mutex_    = nullptr;  // serialises concurrent run() calls
    SemaphoreHandle_t             yielded_sem_  = nullptr;  // router → session: "I've yielded"
    SemaphoreHandle_t             resume_sem_   = nullptr;  // session → router: "you can resume"
    std::atomic<bool>             requested_{false};
    std::atomic<bool>             recovering_{false};  // the held session is a recovery
    RecoverMsFn                   recover_ms_fn_;

    // Held-session state. Guarded by run_mutex_ except where noted.
    std::optional<flarm_session::FlarmDevice> held_dev_;
    bool                                      held_ = false;
    std::atomic<std::int64_t>                 held_deadline_us_{0};
    TaskHandle_t                              watchdog_handle_ = nullptr;
    std::atomic<bool>                         watchdog_stop_{false};
};

}  // namespace session_manager
