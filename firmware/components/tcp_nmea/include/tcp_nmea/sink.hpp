#pragma once

#include <string_view>

namespace tcp_nmea {

// Abstract sink of NMEA lines. The router fans complete `$...*XX` lines out
// to every registered sink. Implementations must be thread-safe and
// non-blocking (drop-oldest is fine; never block the router).
class LineSink {
public:
    virtual ~LineSink() = default;
    virtual void push_line(std::string_view line) = 0;
};

}  // namespace tcp_nmea
