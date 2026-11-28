#pragma once

#include <cstdint>
#include <string_view>

namespace nmea {

// XOR checksum over the bytes BETWEEN '$' and '*' (both exclusive).
// If `body` still has a leading '$' or trailing '*XX', those are not stripped
// by this function — pass only the body bytes you want hashed.
std::uint8_t checksum(std::string_view body);

// Verify a full sentence of the form "$<body>*XX" (optional trailing \r and/or \n).
// Returns true iff the declared checksum matches the computed checksum.
bool verify(std::string_view sentence);

}  // namespace nmea
