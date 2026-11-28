#pragma once

#include <string>
#include <vector>

// Build the ordered sequence of unchecksummed NMEA request bodies that
// declares a full flight (identity + task + waypoints) to a FLARM. Each
// string returned is the body without a leading '$' and without '*CS' —
// callers feed each one to `send_nmea()` / `send_and_wait_pflac()`, which
// takes care of framing and checksumming.
//
// Shape follows FTD-014:
//   $PFLAC,S,PILOT,<pilot>
//   $PFLAC,S,COPIL,<copilot>          (only if non-empty)
//   $PFLAC,S,GLIDERTYPE,<type>
//   $PFLAC,S,GLIDERID,<reg>
//   $PFLAC,S,COMPID,<compid>          (only if non-empty)
//   $PFLAC,S,COMPCLASS,<compclass>    (only if non-empty)
//   $PFLAC,S,NEWTASK,<task name>
//   $PFLAC,S,ADDWP,<DDMMmmmN>,<DDDMMmmmE>,<name>   (x N)

namespace flarm_session {

struct DeclarationWaypoint {
    std::string name;
    double      lat_deg = 0.0;   // decimal degrees, N positive
    double      lon_deg = 0.0;   // decimal degrees, E positive
};

struct Declaration {
    std::string pilot;
    std::string copilot;
    std::string glider_type;
    std::string glider_id;
    std::string comp_id;
    std::string comp_class;
    std::string task_name;
    std::vector<DeclarationWaypoint> waypoints;
};

// Returns the sequence of PFLAC,S,... bodies in send order. Empty return
// on malformed coordinates (any waypoint out of range) — caller should
// validate decl.waypoints before sending anything. Identity fields are
// emitted regardless of required/optional status; only the obviously-
// optional COPIL / COMPID / COMPCLASS are omitted when empty.
std::vector<std::string> build_declaration_nmea(const Declaration& decl);

}  // namespace flarm_session
