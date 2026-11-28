#pragma once

#include <functional>

#include "session_manager/manager.hpp"
#include "uart_bus/bus.hpp"

namespace router {

// On cold boot, if the FLARM is wedged in bincom from a previous session
// (firmware crash, brownout, user reset mid-download), it will be silent.
// This helper listens on UART1 for up to `listen_ms`; if no valid NMEA
// sentence arrives, it sends MSG_EXIT and waits up to `recover_ms` for
// NMEA to resume (~25-40 s boot cycle per memory/project notes).
//
// Returns true if NMEA is flowing when the helper returns; false if we
// gave up waiting. Either way the caller proceeds to start routing —
// a silent FLARM shouldn't prevent WiFi/HTTP from coming up.
//
// Blocking; takes exclusive ownership of the UART for the duration. Use
// `start_boot_recovery_task` instead when the router is already running —
// that variant cooperates with SessionManager to yield the UART.
bool recover_if_needed(uart_bus::UartBus& flarm,
                       int listen_ms  = 60000,
                       int recover_ms = 50000);

// Non-blocking variant. Spawns a FreeRTOS task that:
//   1. Sleeps `listen_ms` to give the already-running router's flarm_rx task
//      a chance to see NMEA. During the wait, the caller-supplied
//      `nmea_seen` predicate is polled (every 100 ms).
//   2. If `nmea_seen()` returns true, exits — FLARM is fine.
//   3. Otherwise acquires a session via `session_mgr.run()` with an empty
//      callback. SessionManager's contract takes care of the rest: the
//      router yields the UART, MSG_EXIT is sent, and it waits up to its
//      internal recovery window (50 s) for NMEA to resume before releasing.
//
// The router must already be started before calling this so the yield
// protocol has someone to signal. `nmea_seen` is typically a one-line
// lambda returning `tel.state().nmea_lines_total > 0`.
// `listen_ms` default of 60000 is deliberate: a Classic FLARM that was sent
// MSG_EXIT by the previous session can take 35-50 s to resume NMEA. Firing
// recovery's own MSG_EXIT at the old 3 s default caught the FLARM mid-reboot
// and wedged it. 60 s gives a legitimately-booting FLARM time to show up
// while still limiting how long we sit silent on a truly wedged unit.
void start_boot_recovery_task(session_manager::SessionManager& mgr,
                               std::function<bool()>            nmea_seen,
                               int                              listen_ms = 60000);

}  // namespace router
