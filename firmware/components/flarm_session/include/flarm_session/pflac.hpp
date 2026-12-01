#pragma once

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "flarm_session/transport.hpp"

// NMEA-mode $PFLAC helpers. These run on the live NMEA stream — no bincom,
// no reboot. They build $PFLAC,R,KEY or $PFLAC,S,KEY,VALUE, send it via
// the existing send_nmea helper, and wait for a matching $PFLAC,A,* reply.
//
// The same helpers back:
//   - the PC-side `flarm_live` subcommands (probe / get / set / declare),
//   - host-tests using FakeTransport,
//   - (indirectly) the firmware router's send_and_wait_pflac, which reuses
//     the same wire format but multiplexes the reply through the router RX
//     task. These free functions are for single-owner use of the UART.

namespace flarm_session {

struct PflacProbeEntry {
    std::string group;      // "Identity", "Privacy", "Ports", etc.
    std::string key;        // raw FLARM key, upper-cased
    bool        supported = false;   // true when ack was Ok (even with empty value)
    std::string value;               // response payload on Ok; empty otherwise
    std::string error;               // error tail on Error ack; "timeout" on no reply
};

struct PflacProbeReport {
    std::vector<PflacProbeEntry> entries;
};

// Read a single key. Returns the value string on Ok, nullopt on Error or
// timeout. If err_out is non-null, the device's error reason (or "timeout")
// is written there for diagnostics.
std::optional<std::string> pflac_get(Transport& t,
                                     std::string_view key,
                                     int timeout_ms = 1000,
                                     std::string* err_out = nullptr);

// Write a single key. Returns true on Ok ack. On Error/timeout returns
// false; err_out (if non-null) carries the reason.
bool pflac_set(Transport& t,
               std::string_view key,
               std::string_view value,
               int timeout_ms = 1000,
               std::string* err_out = nullptr);

// Walk the full known-keys table with reads only, collecting a report.
void pflac_probe(Transport& t,
                 PflacProbeReport& out,
                 int per_key_timeout_ms = 500);

// Format a report as a GitHub-flavoured markdown table. device_label is
// embedded in the H1 (e.g. "Classic FLARM on COM11").
std::string format_probe_markdown(const PflacProbeReport& report,
                                  std::string_view device_label);

// Exposed for tests and for the firmware's capability handler, which reads
// from the same canonical list so firmware + PC probe stay in sync.
struct PflacKnownKey {
    std::string_view group;
    std::string_view key;
    bool             writable;   // false for device-identity / TASK (read-only on spec)
    bool             command = false;  // true for write-only commands (CLEARMEM,
                                       // CLEARLOGS, CLEAROBST). $PFLAC,R,<key>
                                       // returns Error rather than Ok on these,
                                       // so capability classification must
                                       // treat Error as "supported" for them.
};
std::span<const PflacKnownKey> pflac_known_keys();

// Convenience: true if `key` is in the known-keys table AND marked writable.
// Used by http_api to whitelist keys accepted by POST /api/flarm/settings.
bool is_writable_key(std::string_view key);

// True if `key` is a write-only command (CLEARMEM, CLEARLOGS, CLEAROBST).
// Used to skip these in settings-readback / restore replay so a stray empty
// value doesn't fire the wipe.
bool is_command_key(std::string_view key);

// True when the value a FLARM answers to $PFLAC,S,KEY,VALUE is the value that
// was sent. The FLARM writes some values differently: ID comes back as
// "0x3E3E3E" for "3E3E3E" (bench 2026-12-01). So both sides are compared
// after trimming blanks, dropping a "0x" prefix, upper-casing, and dropping
// leading zeros from an all-digit value.
bool pflac_answer_matches(std::string_view sent, std::string_view answer);

}  // namespace flarm_session
