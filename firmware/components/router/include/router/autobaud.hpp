#pragma once

#include "uart_bus/bus.hpp"

namespace router {

struct AutobaudResult {
    bool detected            = false;
    int  baud                = 0;
    bool changed_from_stored = false;
};

inline constexpr int kCandidateBauds[] = {4800, 9600, 19200, 38400, 57600, 115200};

// Sweep UART1 (the FLARM-facing bus) looking for two checksum-valid NMEA
// frames within `lock_window_ms` of each other. Tries `stored_baud` first,
// then walks `kCandidateBauds` minus the stored rate. On lock, leaves the
// bus at the locked baud and returns it. On total miss, restores the bus
// to `stored_baud` and returns `{detected=false, baud=stored_baud}`.
//
// Blocking; up to ~(N candidates) * `per_baud_listen_ms` worst case.
// Caller must not start the router read loop until this returns.
AutobaudResult detect(uart_bus::UartBus& bus,
                      int stored_baud,
                      int per_baud_listen_ms = 2500,
                      int lock_window_ms     = 2000);

}  // namespace router
