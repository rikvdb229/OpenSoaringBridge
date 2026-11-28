#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <string>

namespace nmea {

// Streaming NMEA line assembler.
//
// Feed bytes from the wire via push(); drain complete, checksum-validated
// sentences via pop_line(). Handles:
//   - Arbitrary fragmentation (1-byte reads are fine).
//   - Junk before the first '$'.
//   - A new '$' mid-body (treated as a fresh sentence start; the prior
//     incomplete body is discarded).
//   - Over-length bodies (abandoned; scanner resets to waiting for '$').
//   - Non-hex or mismatched checksums (discarded).
//
// Emitted lines include the leading '$' and trailing "*XX" but no \r or \n.
class LineReader {
public:
    explicit LineReader(std::size_t max_line_bytes = 256,
                        std::size_t max_ready_lines = 64);

    void push(std::span<const std::uint8_t> data);
    std::optional<std::string> pop_line();

    // Visible for tests / debugging.
    std::size_t dropped_count() const { return dropped_; }

private:
    enum class State { Scanning, InBody, InChecksumHi, InChecksumLo };

    void reset_scanner();

    State       state_ = State::Scanning;
    std::string body_;                    // accumulates "$...*" (inclusive of '*' when we transition)
    std::uint8_t calc_checksum_ = 0;
    char         recv_hi_ = 0;
    std::size_t  max_line_;
    // Sanity cap on undrained `ready_` lines. Real consumers (router rx
    // tasks) drain to empty every iteration, so this only kicks in if a
    // consumer falls behind catastrophically — better to drop oldest lines
    // than let the deque grow unbounded.
    std::size_t  max_ready_;
    std::size_t  dropped_ = 0;

    std::deque<std::string> ready_;
};

}  // namespace nmea
