#pragma once

#include <string>
#include <string_view>

namespace nmea {

// Parsed result of a `$PFLAC,A,...` acknowledgement line. The two shapes the
// FLARM can emit in response to a `$PFLAC,R,KEY` or `$PFLAC,S,KEY,VALUE`:
//
//   Success: $PFLAC,A,KEY,VALUE*CS         (value may be empty / multi-field)
//   Error:   $PFLAC,A,ERROR,KEY,REASON*CS  (REASON may be absent)
//   Error:   $PFLAC,A,ERROR*CS or $PFLAC,ERROR*CS  (no key: key is empty;
//            this is what a Classic FLARM sends)
//
// The `A` literal and the special `ERROR` key are spec. Everything else is
// treated as a regular key.
struct PflacAck {
    enum class Kind { NotAck, Ok, Error };

    Kind        kind = Kind::NotAck;
    std::string key;     // upper-cased FLARM key for Ok/Error
    std::string value;   // payload for Ok, reason (possibly empty) for Error
};

// Parse a full NMEA line (leading '$' required, trailing '*XX' optional;
// checksum is NOT re-validated here — the LineReader already did that).
// Trailing \r/\n is tolerated.
//
// Returns Kind::NotAck if the line is not a $PFLAC,A,* sentence.
PflacAck parse_pflac_ack(std::string_view line);

}  // namespace nmea
