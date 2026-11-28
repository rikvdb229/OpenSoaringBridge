#include "telemetry/live_state.hpp"

namespace telemetry {

void Telemetry::on_line(std::string_view line, std::int64_t now_us) {
    std::lock_guard<std::mutex> lk(mu_);
    state_.nmea_lines_total++;
    state_.last_line_us = now_us;

    // Quick dispatch by the first handful of chars (we don't re-parse when
    // nothing matches; unknown sentences still count toward nmea_lines_total
    // for link-health accounting).
    if (line.size() > 6 && line.substr(0, 6) == "$PFLAU") {
        if (auto p = parse_pflau(line)) {
            state_.pflau_rx_count = p->rx;
            state_.pflau_tx       = p->tx;
            state_.pflau_power_ok = p->power;
            state_.pflau_alarm    = p->alarm_level;
            state_.last_pflau_us  = now_us;
            // PFLAU's gps field is a reasonable secondary indicator — when
            // the FLARM has no GPS, GGA may also be absent. Prefer GGA's
            // richer fix_quality / sats / hdop when available, but keep this
            // as a fallback heartbeat.
            if (state_.last_gpgga_us == 0) {
                state_.gps_fix_quality = (p->gps > 0) ? 1 : 0;
            }
        }
    } else if (line.size() > 6 && line.substr(0, 6) == "$PFLAV") {
        if (auto v = parse_pflav(line)) {
            state_.hw_major   = v->hw_major;
            state_.hw_version = std::move(v->hw);
            state_.sw_version = std::move(v->sw);
        }
    } else if (line.size() > 6 &&
               (line.substr(3, 3) == "GGA")) {
        if (auto g = parse_gpgga(line)) {
            state_.gps_fix_quality = g->fix_quality;
            state_.gps_sats        = g->sats;
            state_.gps_hdop        = g->hdop;
            if (g->has_position) {
                state_.lat_deg = g->lat_deg;
                state_.lon_deg = g->lon_deg;
            }
            if (g->has_altitude) state_.alt_m = g->alt_m;
            state_.last_gpgga_us = now_us;
        }
    } else if (line.size() > 6 &&
               (line.substr(3, 3) == "RMC")) {
        if (auto r = parse_gprmc(line)) {
            state_.track_deg = r->track_deg;
            state_.gs_knots  = r->gs_knots;
            phase_.update(r->gs_knots * 1.852, r->active, now_us / 1000);
            state_.airborne  = phase_.airborne();
            state_.landed    = phase_.landed();
            state_.landed_ms = phase_.landed_ms();
            if (r->active) {
                state_.lat_deg  = r->lat_deg;
                state_.lon_deg  = r->lon_deg;
                state_.utc_date = std::move(r->utc_date);
                state_.utc_time = std::move(r->utc_time);
            }
        }
    }
}

LiveState Telemetry::state() const {
    std::lock_guard<std::mutex> lk(mu_);
    return state_;
}

bool Telemetry::airborne() const {
    std::lock_guard<std::mutex> lk(mu_);
    return state_.airborne;
}

LinkMode Telemetry::classify_link(std::int64_t now_us,
                                  bool bincom_in_progress,
                                  std::int64_t stale_us) const {
    if (bincom_in_progress) return LinkMode::Bincom;
    std::lock_guard<std::mutex> lk(mu_);
    // Use the line counter (not the timestamp) as the "have we ever seen
    // any NMEA" sentinel — callers can legitimately pass 0 as a timestamp
    // (e.g. host tests, or an esp_timer not yet initialized).
    if (state_.nmea_lines_total == 0) return LinkMode::Offline;
    if ((now_us - state_.last_line_us) > stale_us) return LinkMode::Offline;
    return LinkMode::Nmea;
}

void Telemetry::reset() {
    std::lock_guard<std::mutex> lk(mu_);
    state_ = LiveState{};
    phase_ = FlightPhase{};
}

void Telemetry::set_serial_3(std::string_view raw) {
    if (raw.empty()) return;
    std::lock_guard<std::mutex> lk(mu_);
    if (raw.size() >= 3) {
        state_.serial_3.assign(raw.substr(raw.size() - 3));
    } else {
        state_.serial_3.assign(3 - raw.size(), '0');
        state_.serial_3.append(raw);
    }
}

void Telemetry::set_serial_full(std::string_view raw) {
    if (raw.empty()) return;
    std::lock_guard<std::mutex> lk(mu_);
    state_.serial_full.assign(raw);
}

void Telemetry::set_igc_serial(std::string_view raw) {
    if (raw.empty()) return;
    std::lock_guard<std::mutex> lk(mu_);
    state_.igc_serial.assign(raw);
}

void Telemetry::set_igc_certified(bool yes) {
    std::lock_guard<std::mutex> lk(mu_);
    state_.is_igc_certified = yes;
}

void Telemetry::set_flarm_baud(int baud, bool detected, bool changed_from_stored) {
    std::lock_guard<std::mutex> lk(mu_);
    state_.flarm_baud_active   = baud;
    state_.flarm_baud_detected = detected;
    state_.flarm_baud_changed  = changed_from_stored;
}

}  // namespace telemetry
