#include "rf_test/logic.hpp"

#include <algorithm>
#include <cstdio>
#include <string_view>

#include "nmea/checksum.hpp"

namespace rf_test {

bool rssi_valid(int rssi) {
    return rssi >= -127 && rssi != 0 && rssi != 127;
}

void record_rssi(LinkStats& link, int rssi) {
    if (!rssi_valid(rssi)) return;
    const auto r = static_cast<std::int8_t>(rssi);
    link.worst = link.samples == 0 ? r : std::min(link.worst, r);
    link.rssi  = r;
    link.rssi_sum += r;
    ++link.samples;
}

void record_ble_rssi(LinkStats& link, int rssi) {
    if (rssi >= kBleRssiFloor) record_rssi(link, rssi);
}

void note_disconnect(LinkStats& link, std::uint16_t reason) {
    link.connected   = false;
    link.last_reason = reason;
    ++link.disconnects;
}

void clear_measurements(LinkStats& link) {
    const bool connected = link.connected;
    link = LinkStats{};
    link.connected = connected;
}

WifiTable::Client* WifiTable::find(const Mac& mac) {
    for (auto& c : clients_) {
        if (c.used && c.mac == mac) return &c;
    }
    return nullptr;
}

WifiTable::Client* WifiTable::find_or_add(const Mac& mac, std::uint32_t now_s) {
    if (Client* c = find(mac)) return c;

    Client* slot = nullptr;
    for (auto& c : clients_) {
        if (!c.used) {
            slot = &c;
            break;
        }
        if (!c.link.connected && (!slot || c.last_seen_s < slot->last_seen_s)) slot = &c;
    }
    if (!slot) return nullptr;
    *slot = Client{};
    slot->used        = true;
    slot->mac         = mac;
    slot->last_seen_s = now_s;
    return slot;
}

void WifiTable::on_join(const Mac& mac, std::uint32_t now_s) {
    Client* c = find_or_add(mac, now_s);
    if (!c) return;
    if (c->joined) note_disconnect(c->link, kReasonSilentRejoin);
    c->joined         = true;
    c->link.connected = true;
    c->last_seen_s    = now_s;
}

void WifiTable::on_leave(const Mac& mac, std::uint16_t reason, std::uint32_t now_s) {
    Client* c = find_or_add(mac, now_s);
    if (!c) return;
    note_disconnect(c->link, reason);
    c->joined      = false;
    c->last_seen_s = now_s;
}

void WifiTable::on_poll(std::span<const StaReading> stations, std::uint32_t now_s) {
    for (auto& c : clients_) c.link.connected = false;
    for (const auto& s : stations) {
        Client* c = find_or_add(s.mac, now_s);
        if (!c) continue;
        c->link.connected = true;
        c->last_seen_s    = now_s;
        record_rssi(c->link, s.rssi);
    }
}

void WifiTable::reset() {
    for (auto& c : clients_) {
        if (c.used && !c.link.connected) {
            c = Client{};
        } else {
            clear_measurements(c.link);
        }
    }
}

bool TestStream::set(bool on, bool real_nmea) {
    if (on && real_nmea) {
        enabled         = false;
        stopped_by_nmea = true;
        return false;
    }
    enabled         = on;
    stopped_by_nmea = false;
    return true;
}

bool TestStream::should_send(bool real_nmea) {
    if (!enabled) return false;
    if (real_nmea) {
        enabled         = false;
        stopped_by_nmea = true;
        return false;
    }
    return true;
}

namespace {

std::string with_checksum(std::string_view sentence) {
    char tail[8];
    std::snprintf(tail, sizeof(tail), "*%02X", nmea::checksum(sentence.substr(1)));
    std::string out(sentence);
    out += tail;
    return out;
}

void append_link(std::string& out, const LinkStats& l) {
    char buf[160];
    if (l.samples == 0) {
        std::snprintf(buf, sizeof(buf),
                      R"("connected":%s,"rssi":null,"worst":null,"avg":null,"samples":0,)"
                      R"("disconnects":%lu,"last_reason":%u)",
                      l.connected ? "true" : "false",
                      static_cast<unsigned long>(l.disconnects),
                      static_cast<unsigned>(l.last_reason));
    } else {
        const long avg = static_cast<long>(l.rssi_sum / static_cast<std::int64_t>(l.samples));
        char rssi[8] = "null";
        if (l.connected) std::snprintf(rssi, sizeof(rssi), "%d", l.rssi);
        std::snprintf(buf, sizeof(buf),
                      R"("connected":%s,"rssi":%s,"worst":%d,"avg":%ld,"samples":%lu,)"
                      R"("disconnects":%lu,"last_reason":%u)",
                      l.connected ? "true" : "false", rssi, l.worst, avg,
                      static_cast<unsigned long>(l.samples),
                      static_cast<unsigned long>(l.disconnects),
                      static_cast<unsigned>(l.last_reason));
    }
    out += buf;
}

}  // namespace

std::array<std::string, kDummySentencesPerTick> dummy_sentences(std::uint32_t tick) {
    const std::uint32_t day_s = tick % 86400U;
    char hms[16];
    std::snprintf(hms, sizeof(hms), "%02u%02u%02u.00",
                  static_cast<unsigned>(day_s / 3600U),
                  static_cast<unsigned>(day_s / 60U % 60U),
                  static_cast<unsigned>(day_s % 60U));

    // Parked at the portal's demo position in the French Alps (44.7051 N,
    // 6.6163 E), the same spot as the ble_nmea mock generator.
    constexpr char kPos[] = "4442.3060,N,00636.9780,E";
    char gga[96];
    char rmc[96];
    std::snprintf(gga, sizeof(gga), "$GPGGA,%s,%s,1,08,0.9,50.0,M,47.0,M,,", hms, kPos);
    std::snprintf(rmc, sizeof(rmc), "$GPRMC,%s,A,%s,0.0,0.0,010126,,,A", hms, kPos);
    return {with_checksum(gga), with_checksum(rmc), with_checksum("$PFLAU,0,1,1,1,0,,0,,,")};
}

void reset(State& state, std::uint32_t now_s) {
    state.wifi.reset();
    clear_measurements(state.ble);
    state.reset_at_s = now_s;
}

std::string to_json(const State& state, std::uint32_t now_s) {
    std::string out;
    out.reserve(1024);
    char buf[96];
    std::snprintf(buf, sizeof(buf), R"({"uptime_s":%lu,"since_reset_s":%lu,"wifi":[)",
                  static_cast<unsigned long>(now_s),
                  static_cast<unsigned long>(now_s - state.reset_at_s));
    out += buf;

    bool first = true;
    for (const auto& c : state.wifi.clients()) {
        if (!c.used) continue;
        if (!first) out += ',';
        first = false;
        std::snprintf(buf, sizeof(buf), R"({"mac":"%02x:%02x:%02x:%02x:%02x:%02x",)",
                      c.mac[0], c.mac[1], c.mac[2], c.mac[3], c.mac[4], c.mac[5]);
        out += buf;
        append_link(out, c.link);
        out += '}';
    }

    std::snprintf(buf, sizeof(buf), R"(],"ble":{"enabled":%s,"subscribed":%s,"notifies":%lu,)",
                  state.ble_enabled ? "true" : "false",
                  state.ble_subscribed ? "true" : "false",
                  static_cast<unsigned long>(state.ble_notifies));
    out += buf;
    append_link(out, state.ble);

    std::snprintf(buf, sizeof(buf),
                  R"(},"stream":{"enabled":%s,"stopped_by_nmea":%s,"lines":%lu}})",
                  state.stream.enabled ? "true" : "false",
                  state.stream.stopped_by_nmea ? "true" : "false",
                  static_cast<unsigned long>(state.stream.lines));
    out += buf;
    return out;
}

}  // namespace rf_test
