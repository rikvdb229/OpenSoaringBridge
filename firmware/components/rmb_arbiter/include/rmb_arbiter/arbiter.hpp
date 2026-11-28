#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>

// RMB arbiter — picks the authoritative $GPRMB feeding the LX160 (and any
// other slave instrument that reads bearing/distance-to-go from UART2 / BLE).
//
// Inputs (all optional at any given time):
//   - Bridge:   bridge-computed $GPRMB from the nav emitter. Always available
//               as long as a nav target is set and we have a GPS fix.
//   - TcpFlarm: $GPRMB sentences received on TCP :2000 (FLARM-port). XCSoar's
//               FLARM driver doesn't typically emit RMB but some apps do.
//   - TcpLx:    $GPRMB sentences received on TCP :4000 (LX-port). LK8000 with
//               the LX_EOS/ERA driver is the canonical emitter.
//   - Ble:      $GPRMB sentences written to the BLE 0xFFE1 characteristic by
//               a phone-side nav app (rare in the wild — XCSoar & SeeYou
//               Navigator don't emit; LK8000 Android does if configured).
//
// Priority: **any** non-stale external source (Tcp / Ble) beats Bridge. The
// pilot may force Bridge via `set_force_bridge(true)` so a misbehaving
// external source can't hijack the display mid-flight.
//
// Staleness: an external submission goes stale after 3 s. Matches the
// typical 1 Hz RMB refresh + some slop; chosen small so the fallback to
// Bridge is snappy if the external app disconnects mid-task.
//
// Thread-safety: public API is mutex-protected. Submissions come from the
// TCP reader tasks + BLE callback + nav emitter task; reads come from the
// nav emitter + HTTP handler. All short critical sections; no blocking.

namespace rmb_arbiter {

enum class Source : int { None = 0, Bridge = 1, TcpFlarm = 2, TcpLx = 3, Ble = 4 };

const char* source_name(Source s);

struct Pick {
    Source      source = Source::None;
    std::string line;          // complete $GPRMB body with leading '$', no trailing CRLF
    bool        has_checksum = false;  // true when submitted line already carried "*XX" (external); false when bridge-computed raw body
    std::int64_t submitted_us = 0;
};

class Arbiter {
public:
    // Default: 3 s staleness, external > bridge, no pilot override.
    Arbiter() = default;

    // Record a new sentence from `source`. `line` is the complete NMEA body;
    // the arbiter stores it as-is and returns it verbatim from pick() when
    // this source wins. For Bridge, pass the pre-framed body WITHOUT the
    // trailing checksum (`has_checksum=false`) so the emitter can add it.
    // For TcpFlarm / TcpLx / Ble, pass the full line AS RECEIVED including
    // `*XX` (`has_checksum=true`) so we never recompute someone else's
    // checksum.
    void submit(Source source, std::string_view line, bool has_checksum,
                std::int64_t now_us);

    // Returns the authoritative sentence for `now_us`. Source::None means
    // no usable input — caller should emit nothing (or a void/V sentence).
    // Priority: any fresh external source (TcpFlarm / TcpLx / Ble — most
    // recent wins) > Bridge.
    Pick pick(std::int64_t now_us) const;

    // Pilot override: when force_bridge is true, pick() ignores all external
    // sources and returns Bridge (or None if Bridge is itself stale). UI
    // toggle lives on the portal's Declaration section.
    void set_force_bridge(bool on);
    bool force_bridge() const;

    // Tuning: external staleness window. Default 3 s. Bridge is considered
    // non-stale while anything was submitted within 10 s (its cadence is
    // 1 Hz anyway, so 10 s is forgiving for a brief nav-emitter hiccup).
    void set_external_stale_us(std::int64_t us);
    void set_bridge_stale_us(std::int64_t us);

private:
    struct Entry {
        std::string  line;
        bool         has_checksum = false;
        std::int64_t submitted_us = 0;
        bool         present      = false;
    };

    mutable std::mutex mu_;
    Entry              bridge_;
    Entry              tcp_flarm_;
    Entry              tcp_lx_;
    Entry              ble_;
    bool               force_bridge_       = false;
    std::int64_t       ext_stale_us_       = 3'000'000;
    std::int64_t       bridge_stale_us_    = 10'000'000;
};

}  // namespace rmb_arbiter
