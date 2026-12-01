#include "flarm_session/pflac.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>

#include "flarm_session/session.hpp"
#include "nmea/pflac_ack.hpp"

namespace flarm_session {

namespace {

std::string upper_copy(std::string_view s) {
    std::string out(s);
    for (char& c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return out;
}

// Canonical known-keys table. Grouped for report readability. Sourced from
// FTD-014-FLARM-Configuration-Specification-1.16; trimmed to keys that are
// plausibly supported on at least one FLARM variant. Also the single source
// of truth for which keys accept writes via POST /api/flarm/settings — the
// handler whitelists against is_writable_key() below.
constexpr std::array<PflacKnownKey, 44> kKnownKeys = {{
    // Identity (writable)
    {"Identity", "PILOT",      true},
    {"Identity", "COPIL",      true},
    {"Identity", "GLIDERID",   true},
    {"Identity", "GLIDERTYPE", true},
    {"Identity", "COMPID",     true},
    {"Identity", "COMPCLASS",  true},
    // FAI-registered IGC flight-recorder serial (PFLAC,R,IGCSER → 3 chars
    // per FTD-014 §3.3.3). Settable once on Classic FLARM-based devices
    // that are IGC-approved; not present on non-IGC Classics. Drives the
    // SSS field of the FAI long-form IGC filename. Probed alongside the
    // other identity keys so we can distinguish IGC vs non-IGC at boot.
    {"Identity", "IGCSER",     false},
    // Privacy (writable)
    {"Privacy", "PRIV",        true},
    {"Privacy", "NOTRACK",     true},
    // Radio / aircraft ID
    {"Radio", "ID",            true},    // user-selectable 6-hex ICAO address
    {"Radio", "RADIOID",       false},   // device-assigned, read-only
    // Ports & NMEA output (writable; which variant works depends on device)
    {"Ports", "BAUD",          true},
    {"Ports", "BAUD1",         true},
    {"Ports", "BAUD2",         true},
    {"Ports", "NMEAOUT",       true},
    {"Ports", "NMEAOUT1",      true},
    {"Ports", "NMEAOUT2",      true},
    // Ranges / warnings (writable on PowerFLARM; Classic rejects)
    {"Ranges", "PCASRANGE",    true},
    {"Ranges", "PCASVRANGE",   true},   // FTD-014 §3.2.9 (SSR/ADS-B module)
    {"Ranges", "ADSBRANGE",    true},
    {"Ranges", "ADSBVRANGE",   true},   // FTD-014 §3.2.11 (SSR/ADS-B module)
    {"Ranges", "PCASBEEP",     true},
    {"Ranges", "ADSBWARNINGS", true},
    // PCAS / Mode-C/S behaviour (PowerFLARM with SSR module)
    {"PCAS", "PCASPFLAU",      true},   // FTD-014 §3.2.2 (per-port aliases below)
    {"PCAS", "PCASPFLAU1",     true},
    {"PCAS", "PCASPFLAU2",     true},
    {"PCAS", "OWNMODEC",       true},   // §3.2.6 (Mode-C-enabled SSR)
    {"PCAS", "MODESALT",       true},   // §3.2.7
    // Task (read-only as an aggregate; individual waypoints go via ADDWP)
    {"Task", "TASK",           false},
    // Device identity (read-only)
    {"Device", "HWVER",        false},
    {"Device", "DEVTYPE",      false},
    {"Device", "SWVER",        false},
    {"Device", "BUILD",        false},
    {"Device", "SER",          false},
    {"Device", "REGION",       false},
    {"Device", "CAP",          false},
    {"Device", "OBSTDB",       false},
    {"Device", "OBSTEXP",      false},
    {"Device", "LIC",          false},
    {"Device", "LS",           false},
    // Config flags (writable on All; bit 1 = competition mode)
    {"Flags", "CFLAGS",        true},
    // Wipe commands. Write-only; $PFLAC,R returns Error so we mark
    // command=true to keep capability classification correct.
    {"Admin", "CLEARMEM",      true, true},   // §3.1.24 Classic FLARM (combined wipe + reboot)
    {"Admin", "CLEARLOGS",     true, true},   // §3.1.25 PowerFLARM (IGC logs only)
    {"Admin", "CLEAROBST",     true, true},   // §3.1.26 PowerFLARM (obstacle DB only)
}};

// Loop on read_nmea until we see a $PFLAC,A,* matching `expected_key`, or
// the wall-clock deadline expires. Returns the parsed ack; kind=NotAck on
// timeout.
//
// Wall time is tracked here (not delegated to read_nmea) because on a live
// FLARM the NMEA stream is continuous: read_nmea returns successfully every
// ~30 ms with an unrelated PFLAU/GPGGA line and resets its per-call budget,
// so without an outer deadline the loop could run indefinitely waiting for
// an ack that's never going to come.
nmea::PflacAck wait_for_ack(Transport& t,
                            std::string_view expected_key,
                            int timeout_ms) {
    using clock = std::chrono::steady_clock;
    const std::string want = upper_copy(expected_key);
    const auto deadline = clock::now() + std::chrono::milliseconds(timeout_ms);
    while (true) {
        const auto now = clock::now();
        if (now >= deadline) break;
        const int remaining = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
        if (remaining <= 0) break;
        auto line = read_nmea(t, remaining);
        if (!line) break;
        auto ack = nmea::parse_pflac_ack(*line);
        if (ack.kind == nmea::PflacAck::Kind::NotAck) continue;
        // A keyless error (Classic FLARM) answers our request; an ack for a
        // different key is ignored.
        const bool keyless_error = ack.kind == nmea::PflacAck::Kind::Error && ack.key.empty();
        if (!keyless_error && ack.key != want) continue;
        return ack;
    }
    return nmea::PflacAck{};  // NotAck / empty — caller treats as timeout.
}

}  // namespace

std::optional<std::string> pflac_get(Transport& t,
                                     std::string_view key,
                                     int timeout_ms,
                                     std::string* err_out) {
    char body[128];
    const int n = std::snprintf(body, sizeof(body), "PFLAC,R,%.*s",
                                static_cast<int>(key.size()), key.data());
    if (n <= 0 || static_cast<std::size_t>(n) >= sizeof(body)) {
        if (err_out) *err_out = "key too long";
        return std::nullopt;
    }
    send_nmea(t, std::string_view(body, static_cast<std::size_t>(n)));

    const auto ack = wait_for_ack(t, key, timeout_ms);
    if (ack.kind == nmea::PflacAck::Kind::Ok) {
        return ack.value;
    }
    if (ack.kind == nmea::PflacAck::Kind::Error) {
        if (err_out) *err_out = ack.value.empty() ? "error" : ack.value;
        return std::nullopt;
    }
    if (err_out) *err_out = "timeout";
    return std::nullopt;
}

bool pflac_set(Transport& t,
               std::string_view key,
               std::string_view value,
               int timeout_ms,
               std::string* err_out) {
    char body[512];
    const int n = std::snprintf(body, sizeof(body), "PFLAC,S,%.*s,%.*s",
                                static_cast<int>(key.size()), key.data(),
                                static_cast<int>(value.size()), value.data());
    if (n <= 0 || static_cast<std::size_t>(n) >= sizeof(body)) {
        if (err_out) *err_out = "key+value too long";
        return false;
    }
    send_nmea(t, std::string_view(body, static_cast<std::size_t>(n)));

    const auto ack = wait_for_ack(t, key, timeout_ms);
    if (ack.kind == nmea::PflacAck::Kind::Ok) return true;
    if (ack.kind == nmea::PflacAck::Kind::Error) {
        if (err_out) *err_out = ack.value.empty() ? "error" : ack.value;
        return false;
    }
    if (err_out) *err_out = "timeout";
    return false;
}

void pflac_probe(Transport& t, PflacProbeReport& out, int per_key_timeout_ms) {
    out.entries.clear();
    out.entries.reserve(kKnownKeys.size());
    for (const auto& kk : kKnownKeys) {
        PflacProbeEntry e;
        e.group = std::string(kk.group);
        e.key   = std::string(kk.key);
        std::string err;
        auto val = pflac_get(t, kk.key, per_key_timeout_ms, &err);
        if (val) {
            e.supported = true;
            e.value     = std::move(*val);
        } else {
            e.supported = false;
            e.error     = std::move(err);
        }
        // wait_for_ack already discards non-PFLAC lines (PFLAU, GPGGA, ...)
        // that buffer up between requests, so no extra flush is needed.
        out.entries.push_back(std::move(e));
    }
}

std::string format_probe_markdown(const PflacProbeReport& report,
                                  std::string_view device_label) {
    std::string md;
    md.reserve(4096);
    md += "# $PFLAC probe — ";
    md.append(device_label);
    md += "\n\n";
    md += "| Group | Key | Supported | Value | Notes |\n";
    md += "|---|---|---|---|---|\n";

    std::string current_group;
    for (const auto& e : report.entries) {
        md += "| ";
        md.append(e.group);
        md += " | `";
        md.append(e.key);
        md += "` | ";
        md += e.supported ? "yes" : "no";
        md += " | ";
        if (e.supported) {
            // Escape pipe characters in the value so the table stays intact.
            for (char c : e.value) {
                if (c == '|') md += "\\|";
                else if (c == '\n') md += "\\n";
                else md.push_back(c);
            }
        }
        md += " | ";
        md.append(e.error);
        md += " |\n";
    }
    return md;
}

std::span<const PflacKnownKey> pflac_known_keys() {
    return {kKnownKeys.data(), kKnownKeys.size()};
}

bool is_writable_key(std::string_view key) {
    for (const auto& kk : kKnownKeys) {
        if (kk.key == key) return kk.writable;
    }
    return false;
}

bool is_command_key(std::string_view key) {
    for (const auto& kk : kKnownKeys) {
        if (kk.key == key) return kk.command;
    }
    return false;
}

namespace {

std::string normalise_answer(std::string_view v) {
    while (!v.empty() && v.front() == ' ') v.remove_prefix(1);
    while (!v.empty() && v.back() == ' ')  v.remove_suffix(1);
    if (v.size() > 2 && v[0] == '0' && (v[1] == 'x' || v[1] == 'X')) v.remove_prefix(2);
    std::string s(v);
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    const bool digits = !s.empty() &&
        std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
    if (digits) {
        const auto nz = s.find_first_not_of('0');
        s = (nz == std::string::npos) ? "0" : s.substr(nz);
    }
    return s;
}

}  // namespace

bool pflac_answer_matches(std::string_view sent, std::string_view answer) {
    return normalise_answer(sent) == normalise_answer(answer);
}

}  // namespace flarm_session
