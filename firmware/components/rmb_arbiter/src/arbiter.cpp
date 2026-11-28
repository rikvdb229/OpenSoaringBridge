#include "rmb_arbiter/arbiter.hpp"

namespace rmb_arbiter {

const char* source_name(Source s) {
    switch (s) {
        case Source::Bridge:   return "bridge";
        case Source::TcpFlarm: return "tcp_flarm";
        case Source::TcpLx:    return "tcp_lx";
        case Source::Ble:      return "ble";
        default:               return "none";
    }
}

void Arbiter::submit(Source source, std::string_view line, bool has_checksum,
                     std::int64_t now_us) {
    if (line.empty()) return;
    std::lock_guard<std::mutex> lk(mu_);
    Entry* e = nullptr;
    switch (source) {
        case Source::Bridge:   e = &bridge_;    break;
        case Source::TcpFlarm: e = &tcp_flarm_; break;
        case Source::TcpLx:    e = &tcp_lx_;    break;
        case Source::Ble:      e = &ble_;       break;
        default:               return;
    }
    e->line         = std::string(line);
    e->has_checksum = has_checksum;
    e->submitted_us = now_us;
    e->present      = true;
}

Pick Arbiter::pick(std::int64_t now_us) const {
    std::lock_guard<std::mutex> lk(mu_);

    auto to_pick = [](Source s, const Entry& e) {
        Pick p;
        p.source       = s;
        p.line         = e.line;
        p.has_checksum = e.has_checksum;
        p.submitted_us = e.submitted_us;
        return p;
    };

    struct Candidate { Source s; const Entry* e; };
    const Candidate exts[] = {
        {Source::TcpFlarm, &tcp_flarm_},
        {Source::TcpLx,    &tcp_lx_},
        {Source::Ble,      &ble_},
    };

    if (!force_bridge_) {
        // Most-recent fresh external wins. This lets a newly-connected client
        // on any port override a stale stream from another port without
        // priority surprises.
        const Candidate* best = nullptr;
        for (const auto& c : exts) {
            if (!c.e->present) continue;
            if ((now_us - c.e->submitted_us) > ext_stale_us_) continue;
            if (!best || c.e->submitted_us > best->e->submitted_us) {
                best = &c;
            }
        }
        if (best) return to_pick(best->s, *best->e);
    }

    const bool br_fresh = bridge_.present
                          && (now_us - bridge_.submitted_us) <= bridge_stale_us_;
    if (br_fresh) return to_pick(Source::Bridge, bridge_);
    return Pick{};
}

void Arbiter::set_force_bridge(bool on) {
    std::lock_guard<std::mutex> lk(mu_);
    force_bridge_ = on;
}
bool Arbiter::force_bridge() const {
    std::lock_guard<std::mutex> lk(mu_);
    return force_bridge_;
}
void Arbiter::set_external_stale_us(std::int64_t us) {
    std::lock_guard<std::mutex> lk(mu_);
    ext_stale_us_ = us;
}
void Arbiter::set_bridge_stale_us(std::int64_t us) {
    std::lock_guard<std::mutex> lk(mu_);
    bridge_stale_us_ = us;
}

}  // namespace rmb_arbiter
