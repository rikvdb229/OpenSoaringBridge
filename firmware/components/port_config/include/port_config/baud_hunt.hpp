#pragma once
#include <cstddef>
#include <cstdint>

// Finds the FLARM's baud rate again while the bridge is running.
//
// The search at boot (router::detect) runs in the first seconds after power-on.
// A FLARM powered through the bridge is still starting then and sends nothing,
// so the search misses and the bridge stays on its stored rate. Bench
// 2026-11-23: a FLARM at 4800 baud stayed "Offline" for ten minutes.
//
// A wrong rate shows as bytes without valid sentences. A silent line shows as
// no bytes at all, and is left alone: a FLARM that is off, restarting or in a
// binary session must not make the rate wander. Pure logic, host-tested.
namespace port_config {

class BaudHunt {
public:
    static constexpr std::int64_t kQuietUs   = 10'000'000;  // no valid line this long
    static constexpr std::size_t  kJunkBytes = 64;          // and this much noise
    static constexpr std::int64_t kDwellUs   = 3'000'000;   // listen per candidate
    static constexpr int          kLockLines = 2;
    static constexpr int kCandidates[] = {4800, 9600, 19200, 38400, 57600, 115200};

    explicit BaudHunt(int baud) : home_(baud), cur_(baud) {}

    // Call after every read with the bytes read and the valid sentences in
    // them. Returns a baud rate the caller must switch the port to, or 0.
    int feed(std::int64_t now_us, std::size_t bytes, std::size_t valid_lines) {
        if (last_valid_us_ < 0) last_valid_us_ = now_us;
        if (!hunting_) {
            if (valid_lines > 0) { last_valid_us_ = now_us; junk_ = 0; return 0; }
            junk_ += bytes;
            if (now_us - last_valid_us_ < kQuietUs || junk_ < kJunkBytes) return 0;
            hunting_ = true;
            idx_ = -1;
            return next(now_us);
        }
        lines_here_ += static_cast<int>(valid_lines);
        if (lines_here_ >= kLockLines) {
            hunting_ = false;
            locked_  = (cur_ != home_);
            home_    = cur_;
            last_valid_us_ = now_us;
            junk_ = 0;
            return 0;
        }
        if (now_us - dwell_start_us_ < kDwellUs) return 0;
        return next(now_us);
    }

    // True once after a search settled on a rate other than the one it started from.
    bool take_locked(int& baud) {
        if (!locked_) return false;
        locked_ = false;
        baud = home_;
        return true;
    }

    // Start the clock again, for example after a FLARM session. Returns the
    // rate the port must be on (the last known good one).
    int reset(std::int64_t now_us) {
        hunting_ = false;
        junk_ = 0;
        last_valid_us_ = now_us;
        cur_ = home_;
        return home_;
    }

    bool hunting() const { return hunting_; }
    int  baud() const { return cur_; }

private:
    int next(std::int64_t now_us) {
        const int n = static_cast<int>(sizeof(kCandidates) / sizeof(kCandidates[0]));
        do { ++idx_; } while (idx_ < n && kCandidates[idx_] == home_);
        lines_here_ = 0;
        dwell_start_us_ = now_us;
        if (idx_ >= n) {            // tried them all: back to the known rate
            hunting_ = false;
            junk_ = 0;
            last_valid_us_ = now_us;
            cur_ = home_;
            return home_;
        }
        cur_ = kCandidates[idx_];
        return cur_;
    }

    int          home_;
    int          cur_;
    bool         hunting_ = false;
    bool         locked_  = false;
    int          idx_ = -1;
    int          lines_here_ = 0;
    std::size_t  junk_ = 0;
    std::int64_t last_valid_us_ = -1;
    std::int64_t dwell_start_us_ = 0;
};

}  // namespace port_config
