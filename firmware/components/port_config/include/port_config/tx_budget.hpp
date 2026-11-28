#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace port_config {

// How much may wait to be sent on one instrument port.
//
// An instrument wire carries baud/10 bytes per second. The FLARM can send more
// than that (a full traffic picture at 19200 baud into a 4800 or 9600 baud
// instrument). The bridge must then drop what does not fit: it must never wait
// for the wire, because the task that feeds the wire also feeds the apps.
//
// TxBudget models the bytes still waiting as a bucket that drains at the wire
// speed. A line is admitted when it fits under the limit, and dropped whole
// otherwise. Position, waypoint and FLARM alarm lines ("essential") may use the whole
// limit; everything else must leave kEssentialReserve free, so traffic can
// never crowd out the position or a collision alarm.
//
// The limit is 1.5 s of wire capacity: enough to absorb the FLARM's
// once-a-second burst, and it bounds how late a line can reach the instrument.
// Pure and host-tested; the caller supplies the clock and the locking.
class TxBudget {
public:
    static constexpr std::size_t kEssentialReserve = 200;   // GGA + RMC + PFLAU
    static constexpr std::size_t kMinLimit         = 400;
    static constexpr std::size_t kMaxLimit         = 1536;

    explicit TxBudget(int baud) { set_baud(baud); }

    void set_baud(int baud) {
        bytes_per_s_ = static_cast<std::size_t>(std::max(baud, 300)) / 10;
        limit_ = std::clamp(bytes_per_s_ * 3 / 2, kMinLimit, kMaxLimit);
    }

    std::size_t limit() const { return limit_; }

    // Bytes still waiting at `now_us`.
    std::size_t backlog(std::int64_t now_us) {
        drain(now_us);
        return backlog_milli_ / 1000;
    }

    // True when a line of `len` bytes may be sent now; it is then counted as
    // waiting. False when it must be dropped.
    bool admit(std::size_t len, bool essential, std::int64_t now_us) {
        drain(now_us);
        const std::size_t waiting = backlog_milli_ / 1000;
        const std::size_t reserve = essential ? 0 : kEssentialReserve;
        if (waiting + len + reserve > limit_) {
            ++dropped_;
            return false;
        }
        backlog_milli_ += static_cast<std::uint64_t>(len) * 1000;
        return true;
    }

    std::uint32_t dropped() const { return dropped_; }

private:
    void drain(std::int64_t now_us) {
        if (last_us_ != 0 && now_us > last_us_) {
            // bytes * 1000 drained = us * bytes_per_s / 1000
            const std::uint64_t gone =
                static_cast<std::uint64_t>(now_us - last_us_) * bytes_per_s_ / 1000;
            backlog_milli_ = (gone >= backlog_milli_) ? 0 : backlog_milli_ - gone;
        }
        last_us_ = now_us;
    }

    std::size_t   bytes_per_s_   = 480;
    std::size_t   limit_         = 720;
    std::uint64_t backlog_milli_ = 0;   // waiting bytes x 1000
    std::int64_t  last_us_       = 0;
    std::uint32_t dropped_       = 0;
};

}  // namespace port_config
