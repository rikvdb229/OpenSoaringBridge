#pragma once

// What an app (Bluetooth or WiFi/TCP) may send to the FLARM.
//
// Bluetooth has no pairing: any phone in range can connect and write lines,
// and those lines reach the FLARM. On the ground that is how SeeYou Navigator
// and XCSoar declare a task or change FLARM settings, so it stays allowed.
// In flight an app may only ask the FLARM questions ($PFLAx,R,...) and mark a
// pilot event ($PFLAI,PILOTEVENT). Settings writes, task declarations, a FLARM
// restart ($PFLAR) and the binary mode ($PFLAX, which stops traffic output)
// are refused: a stranger's phone must not be able to switch a FLARM to
// stealth, change its radio ID or silence it during a flight.
//
// "In flight" is telemetry's FlightPhase: airborne after 10 s above 50 km/h
// with a GPS fix, landed after 60 s below 10 km/h. The router sets the flag;
// the TCP and Bluetooth paths read it. The Goto waypoint ($xxRMB) is routed
// before this check and is not affected. The portal is not an app: it is
// reached only with the WiFi password.
//
// Pure apart from the flag, so the host tests can check it.

#include <atomic>
#include <string_view>

namespace port_config {

inline std::atomic<bool> g_airborne{false};

inline void set_airborne(bool yes) { g_airborne.store(yes, std::memory_order_relaxed); }
inline bool airborne() { return g_airborne.load(std::memory_order_relaxed); }

// True for a read-only FLARM query: "$PFLAx,R" followed by ',' or '*' or the
// end, e.g. "$PFLAC,R,RADIOID", "$PFLAE,R*..", "$PFLAV,R".
inline bool is_flarm_query(std::string_view line) {
    if (line.size() < 8 || line.substr(0, 5) != "$PFLA") return false;
    if (line[6] != ',' || line[7] != 'R') return false;
    return line.size() == 8 || line[8] == ',' || line[8] == '*';
}

inline bool is_pilot_event(std::string_view line) {
    return line.substr(0, 17) == "$PFLAI,PILOTEVENT";
}

// May an app's line go to the FLARM now?
inline bool app_may_send_to_flarm(std::string_view line, bool in_flight) {
    if (!in_flight) return true;
    return is_flarm_query(line) || is_pilot_event(line);
}

// May an app start a binary (bincom) session now? Never in flight: the FLARM
// stops sending traffic data while it is in binary mode.
inline bool app_may_start_binary(bool in_flight) { return !in_flight; }

}  // namespace port_config
