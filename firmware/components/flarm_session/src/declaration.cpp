#include "flarm_session/declaration.hpp"

#include "flarm_session/coord.hpp"

namespace flarm_session {

namespace {

void push_optional(std::vector<std::string>& out, std::string_view key, std::string_view value) {
    if (value.empty()) return;
    out.emplace_back(std::string("PFLAC,S,") + std::string(key) + "," + std::string(value));
}

void push_required(std::vector<std::string>& out, std::string_view key, std::string_view value) {
    // Required fields go on the wire even when empty — this matches the
    // spec's PILOT/GLIDERTYPE behaviour and lets the caller clear a field
    // by passing "".
    out.emplace_back(std::string("PFLAC,S,") + std::string(key) + "," + std::string(value));
}

}  // namespace

std::vector<std::string> build_declaration_nmea(const Declaration& decl) {
    std::vector<std::string> out;
    out.reserve(8 + decl.waypoints.size());

    push_required(out, "PILOT",      decl.pilot);
    push_optional(out, "COPIL",      decl.copilot);
    push_required(out, "GLIDERTYPE", decl.glider_type);
    push_required(out, "GLIDERID",   decl.glider_id);
    push_optional(out, "COMPID",     decl.comp_id);
    push_optional(out, "COMPCLASS",  decl.comp_class);

    // NEWTASK wipes any existing task and sets the task name in one step.
    out.emplace_back(std::string("PFLAC,S,NEWTASK,") + decl.task_name);

    // The FLARM treats the first and the last ADDWP as take-off and landing
    // (FTD-014, ADDWP), and zero coordinates mean "not given". Without these
    // two lines the pilot's start and finish would be recorded as take-off
    // and landing, and the task in the IGC file would lose both.
    out.emplace_back("PFLAC,S,ADDWP,0000000N,00000000E,TAKEOFF");

    for (const auto& wp : decl.waypoints) {
        const auto lat = lat_deg_to_flarm(wp.lat_deg);
        const auto lon = lon_deg_to_flarm(wp.lon_deg);
        if (lat.empty() || lon.empty()) {
            // Malformed coord anywhere in the task invalidates the whole
            // declaration — bail with an empty list so the caller doesn't
            // write half a task.
            out.clear();
            return out;
        }
        out.emplace_back("PFLAC,S,ADDWP," + lat + "," + lon + "," + wp.name);
    }
    out.emplace_back("PFLAC,S,ADDWP,0000000N,00000000E,LANDING");
    return out;
}

}  // namespace flarm_session
