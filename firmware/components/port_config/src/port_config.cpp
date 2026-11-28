#include "port_config/port_config.hpp"
#include "ddb_scanner/ddb_scanner.hpp"

#include <cstdio>
#include <cstring>
#include <mutex>

namespace port_config {

// On-flash per-port layout (little-endian, byte-packed — never memcpy the
// struct, padding must not leak into the format):
//   off 0  : baud_rate          u32 LE
//   off 4  : filter_mode        u8
//   off 5  : role               u8
//   off 6  : detected_family    u8
//   off 7  : auto_detect_enabled u8 (0/1)
//   off 8  : forward_waypoint    u8 (0/1)
//   off 9  : detected_id        char[32] (NUL-padded; last byte forced NUL)
//   off 41 : tcp_port           u16 LE   (0 = role default; was reserved[0..1])
//   off 43 : pass_mask          u16 LE   (Custom filter classes; was reserved[2..3])
//   off 45 : reserved           u8[3] (zero)
//   --------------------------------------- = 48 bytes
// The whole blob is a 1-byte version prefix followed by 3 port blocks.
static_assert(kPortCfgBlobPortSize == 48, "per-port blob layout drift");
static_assert(kPortCfgBlobSize == 1 + 3 * 48, "port_config blob layout drift");

namespace {
constexpr std::size_t kIdLen = sizeof(PortConfig::detected_id);  // 32

void write_port(const PortConfig& p, std::uint8_t* d) {
    d[0] = static_cast<std::uint8_t>(p.baud_rate & 0xFF);
    d[1] = static_cast<std::uint8_t>((p.baud_rate >> 8) & 0xFF);
    d[2] = static_cast<std::uint8_t>((p.baud_rate >> 16) & 0xFF);
    d[3] = static_cast<std::uint8_t>((p.baud_rate >> 24) & 0xFF);
    d[4] = p.filter_mode;
    d[5] = p.role;
    d[6] = p.detected_family;
    d[7] = p.auto_detect_enabled ? 1 : 0;
    d[8] = p.forward_waypoint ? 1 : 0;

    // Copy at most kIdLen-1 source bytes (stopping at any embedded NUL),
    // then force the final byte NUL so the stored field is terminated.
    std::size_t n = 0;
    for (; n < kIdLen - 1 && p.detected_id[n] != '\0'; ++n) {
        d[9 + n] = static_cast<std::uint8_t>(p.detected_id[n]);
    }
    for (std::size_t i = n; i < kIdLen; ++i) d[9 + i] = 0;  // pad incl. terminator

    // tcp_port (u16 LE) in the first 2 formerly-reserved bytes (off 41..42).
    d[9 + kIdLen]     = static_cast<std::uint8_t>(p.tcp_port & 0xFF);
    d[9 + kIdLen + 1] = static_cast<std::uint8_t>((p.tcp_port >> 8) & 0xFF);

    // pass_mask (u16 LE) in the next 2 formerly-reserved bytes (off 43..44).
    d[9 + kIdLen + 2] = static_cast<std::uint8_t>(p.pass_mask & 0xFF);
    d[9 + kIdLen + 3] = static_cast<std::uint8_t>((p.pass_mask >> 8) & 0xFF);

    for (std::size_t i = 9 + kIdLen + 4; i < kPortCfgBlobPortSize; ++i) d[i] = 0;  // reserved
}

void read_port(const std::uint8_t* d, PortConfig& p) {
    p.baud_rate = static_cast<std::uint32_t>(d[0]) |
                  (static_cast<std::uint32_t>(d[1]) << 8) |
                  (static_cast<std::uint32_t>(d[2]) << 16) |
                  (static_cast<std::uint32_t>(d[3]) << 24);
    p.filter_mode          = d[4];
    p.role                 = d[5];
    p.detected_family      = d[6];
    p.auto_detect_enabled  = (d[7] != 0);
    p.forward_waypoint     = (d[8] != 0);

    // Copy the 32-byte id field, then force NUL-termination regardless of
    // what was on flash (a corrupt/unterminated blob must not run a later
    // std::string/JSON copy off the end).
    std::memcpy(p.detected_id, d + 9, kIdLen);
    p.detected_id[kIdLen - 1] = '\0';

    // tcp_port (u16 LE). Pre-2026-06-18 blobs had these bytes zeroed → 0,
    // which the caller resolves to default_tcp_port().
    p.tcp_port = static_cast<std::uint16_t>(d[9 + kIdLen]) |
                 (static_cast<std::uint16_t>(d[9 + kIdLen + 1]) << 8);

    // pass_mask (u16 LE). Blobs from before 2026-11-22 had these bytes zeroed.
    p.pass_mask = static_cast<std::uint16_t>(d[9 + kIdLen + 2]) |
                  (static_cast<std::uint16_t>(d[9 + kIdLen + 3]) << 8);
}
}  // namespace

namespace {
// Guards the function-local-static PortArray returned by live_ports(). All
// post-boot access (HTTP task writes, nav_emitter task reads) goes through
// snapshot()/update() under this mutex; the bare live_ports() reference is
// used only for the single-threaded boot load before any task starts.
std::mutex& live_mutex() {
    static std::mutex m;
    return m;
}
}  // namespace

PortArray& live_ports() {
    // Function-local static: single process-wide instance, value-initialized
    // to compiled defaults (all-zero -> port[0..2] disabled, baud 0). app_main
    // overwrites it from NVS at boot via config_store::load_port_cfg(); if no
    // blob exists (pre-migration / factory reset) the defaults stand.
    static PortArray instance{};
    return instance;
}

PortArray snapshot() {
    std::lock_guard<std::mutex> lk(live_mutex());
    return live_ports();  // copy under the lock
}

void update(const PortArray& p) {
    std::lock_guard<std::mutex> lk(live_mutex());
    live_ports() = p;
}

std::uint16_t sentence_class(std::string_view line) {
    if (line.size() < 6 || line[0] != '$') return 0;
    if (line[1] == 'P') {
        // Proprietary: the whole tag counts, and it must end there, so a
        // longer tag such as "$PFLAUX" is not taken for "$PFLAU".
        const std::string_view tag = line.substr(0, 6);
        const bool ends = line.size() == 6 || line[6] == ',' || line[6] == '*';
        if (ends && tag == "$PFLAU") return kPassPflau;
        if (ends && tag == "$PFLAA") return kPassPflaa;
        if (ends && tag == "$PGRMZ") return kPassPgrmz;
        return kPassOther;
    }
    const std::string_view type = line.substr(3, 3);  // after the 2-letter talker
    if (type == "GGA") return kPassGga;
    if (type == "RMC") return kPassRmc;
    if (type == "GSA") return kPassGsa;
    if (type == "RMB") return kPassRmb;
    return kPassOther;
}

std::uint16_t pass_mask_for(std::uint8_t filter_mode, std::uint16_t custom_mask) {
    switch (static_cast<Filter>(filter_mode)) {
        case Filter::Off:           return 0;
        case Filter::AllTrafficGps: return kPassGga | kPassRmc | kPassGsa | kPassPgrmz
                                         | kPassPflau | kPassPflaa | kPassRmb;
        case Filter::GpsOnly:       return kPassGga | kPassRmc | kPassRmb;
        case Filter::TrafficOnly:   return kPassPflau | kPassPflaa;
        case Filter::Raw:           return 0xFFFF;
        case Filter::Custom:        return static_cast<std::uint16_t>(
                                        (custom_mask & kPassUserBits) | kPassRmb);
    }
    return kPassGga | kPassRmc | kPassRmb;  // unknown value: GPS only
}

std::uint16_t pass_mask_for_port(const PortConfig& port) {
    std::uint16_t mask = pass_mask_for(port.filter_mode, port.pass_mask);
    if (static_cast<Role>(port.role) != Role::InstrumentIn) {
        mask = static_cast<std::uint16_t>(mask & ~kPassRmb);
    }
    return mask;
}

bool accepts_app_input(Role role) {
    return role == Role::InstrumentIn || role == Role::Auto;
}

bool passes(std::uint16_t mask, std::string_view line) {
    return (sentence_class(line) & mask) != 0;
}

bool default_forward_waypoint(Role role) {
    // Only an instrument consumes $GPRMB; everything else stays silent.
    return role == Role::InstrumentIn;
}

std::uint16_t default_tcp_port(std::size_t port_index) {
    switch (port_index) {
        case 0:  return std::uint16_t{2000};   // FLARM (bincom-capable)
        case 1:  return std::uint16_t{8880};   // INSTR1 (P2)
        case 2:  return std::uint16_t{8881};   // INSTR2 (P3)
        default: return std::uint16_t{0};
    }
}

std::uint16_t resolve_tcp_port(std::size_t port_index, std::uint16_t stored, int legacy) {
    if (stored != 0) return stored;
    if (legacy > 0 && legacy < 65536) return static_cast<std::uint16_t>(legacy);
    return default_tcp_port(port_index);
}

bool is_valid_tcp_port(std::uint16_t port) {
    // XCSoar device-config TCP-port dropdown preset list (verified 2026-05-08).
    switch (port) {
        case 23:    case 2000:  case 4000:  case 4352:  case 4353:
        case 8880:  case 8881:  case 8882:  case 10110:
            return true;
        default:
            return false;
    }
}

PortArray migrate_from_v1(int instr_filt, std::uint32_t instr_baud) {
    PortArray ports{};  // value-init: all fields zero/false, role=Disabled(0)

    // port[0] = FLARM: keep the default role (FLARM is special-cased
    // elsewhere, never InstrumentIn), FLARM-default baud, never forwards.
    ports[0].baud_rate        = kFlarmDefaultBaud;
    ports[0].forward_waypoint = false;

    // port[1] = INSTR1 (P2): the single V1 instrument port.
    ports[1].role             = static_cast<std::uint8_t>(Role::InstrumentIn);
    ports[1].baud_rate        = instr_baud;
    ports[1].filter_mode      = static_cast<std::uint8_t>(instr_filt);
    ports[1].forward_waypoint = default_forward_waypoint(Role::InstrumentIn);

    // port[2] = INSTR2 (P3): absent in V1 -> disabled, all-default.
    // (left as the value-initialized default)

    return ports;
}

std::string to_api_json(const PortArray& ports, const std::array<bool,3>& link_live) {
    // Fixed display names by index — see PortArray comment: [0]=FLARM,
    // [1]=INSTR1(P2), [2]=INSTR2(P3).
    static const char* const kNames[3] = {"FLARM", "INSTR1", "INSTR2"};

    std::string out;
    out.reserve(512);
    out.push_back('[');
    for (std::size_t i = 0; i < ports.size(); ++i) {
        if (i != 0) out.push_back(',');
        const PortConfig& p = ports[i];

        // Numeric / bool scalars via snprintf, then the escaped string field.
        // tcp_port is the resolved listener port (role default when unset) so
        // the UI shows the port actually in use, not a bare 0.
        const unsigned tcp_port = p.tcp_port != 0
                                      ? static_cast<unsigned>(p.tcp_port)
                                      : static_cast<unsigned>(default_tcp_port(i));
        char head[240];
        std::snprintf(head, sizeof(head),
            "{\"name\":\"%s\",\"role\":%u,\"filter\":%u,\"pass\":%u,\"baud\":%u,"
            "\"tcp_port\":%u,"
            "\"forward_waypoint\":%s,\"auto_detect\":%s,"
            "\"detected_family\":%u,\"detected_id\":",
            kNames[i],
            static_cast<unsigned>(p.role),
            static_cast<unsigned>(p.filter_mode),
            static_cast<unsigned>(p.pass_mask & kPassUserBits),
            static_cast<unsigned>(p.baud_rate),
            tcp_port,
            p.forward_waypoint ? "true" : "false",
            p.auto_detect_enabled ? "true" : "false",
            static_cast<unsigned>(p.detected_family));
        out.append(head);

        // detected_id is a NUL-guaranteed char[32]; treat as a C-string and
        // JSON-escape it via ddb_scanner's shared escaper (emits the quotes).
        ddb_scanner::append_json_string(out, p.detected_id);

        // link_live closes the object.
        out.append(",\"link_live\":");
        out.append(link_live[i] ? "true" : "false");
        out.push_back('}');
    }
    out.push_back(']');
    return out;
}

std::size_t serialize(const PortArray& ports, std::uint8_t* buf, std::size_t cap) {
    if (buf == nullptr || cap < kPortCfgBlobSize) return 0;
    buf[0] = kPortCfgBlobVersion;
    for (std::size_t i = 0; i < ports.size(); ++i) {
        write_port(ports[i], buf + 1 + i * kPortCfgBlobPortSize);
    }
    return kPortCfgBlobSize;
}

bool deserialize(const std::uint8_t* buf, std::size_t len, PortArray& out) {
    if (buf == nullptr || len < kPortCfgBlobSize) return false;
    if (buf[0] != kPortCfgBlobVersion) return false;
    for (std::size_t i = 0; i < out.size(); ++i) {
        read_port(buf + 1 + i * kPortCfgBlobPortSize, out[i]);
    }
    return true;
}

}  // namespace port_config
