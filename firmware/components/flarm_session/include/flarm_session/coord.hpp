#pragma once

#include <optional>
#include <string>
#include <string_view>

// Decimal degrees <-> FLARM IGC-format coordinate strings.
// FLARM uses degrees + minutes + 1/1000-minute units:
//   latitude  = DDMMmmmN  (or S)   -> 8 chars
//   longitude = DDDMMmmmE (or W)   -> 9 chars
//
// Example: 50.8410 N -> "5050460N"   (50 deg, 50.460 min)
//           3.2710 E -> "00316260E"  (3 deg, 16.260 min)
//
// Used by the task declaration builder to convert user-entered decimal
// degrees into the exact shape the FLARM $PFLAC,S,ADDWP sentence wants.

namespace flarm_session {

// Valid input range: [-90, 90]. Returns empty string on out-of-range input.
std::string lat_deg_to_flarm(double deg);

// Valid input range: [-180, 180].
std::string lon_deg_to_flarm(double deg);

// Parse "DDMMmmmN" / "DDMMmmmS" -> signed decimal degrees. Returns nullopt
// on malformed input (wrong length, non-digits, missing hemisphere).
std::optional<double> flarm_to_lat_deg(std::string_view s);

// Parse "DDDMMmmmE" / "DDDMMmmmW" -> signed decimal degrees.
std::optional<double> flarm_to_lon_deg(std::string_view s);

}  // namespace flarm_session
